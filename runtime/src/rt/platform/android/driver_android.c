/* Android entry point: the counterpart of driver.c's main() for the APK.
 *
 * Layout on the device (the app's external files dir, /sdcard/Android/data/<pkg>/files, which the
 * app reads and writes without storage permission and adb can push into):
 *   *.iso                    the player's own disc image (the first one found), or iso= in launch.cfg
 *   graphics.cfg, controls.cfg, twinstick.cfg, cheats.cfg, memstick/, textures/, mods/, screenshots/
 *   run.err / run.out        logs (also mirrored to logcat for errors)
 *   assets/vfpu/*.dat, font/*.pgf, image.bin   copied from the APK on first start / after an update
 *
 * The game's recompiled code is libgame.so (built from the player's disc on their PC), loaded with
 * dlopen and handed the runtime table exactly like game.dll on Windows (recomp.h SrApi). */
#include "recomp.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <ucontext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SR_VERSION
#define SR_VERSION "0.0.0"
#endif
#define TAG "T3B"
#define GAME_BASE 0x08804000u

extern int sr_sched_on; extern int32_t sr_timeslice;
uint32_t sr_lwl(uint32_t, uint32_t); uint32_t sr_lwr(uint32_t, uint32_t);
void sr_swl(uint32_t, uint32_t); void sr_swr(uint32_t, uint32_t);

static void fatal(const char *msg) {
    __android_log_print(ANDROID_LOG_ERROR, TAG, "%s", msg);
    fprintf(stderr, "%s\n", msg);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The 3rd Birthday", msg, NULL);
}

static int load_game(void) {
    /* Game code built on the phone (imported disc) lives in the app's private files dir; an APK
     * built on a PC carries it as lib/libgame.so instead. */
    void *m = NULL;
    {
        const char *in = SDL_GetAndroidInternalStoragePath();
        char p[512];
        if (in) {
            snprintf(p, sizeof(p), "%s/game/libgame.so", in);
            if (access(p, R_OK) == 0) {
                m = dlopen(p, RTLD_NOW | RTLD_LOCAL);
                fprintf(stderr, "game: %s %s%s\n", p, m ? "loaded" : "failed: ", m ? "" : dlerror());
            }
        }
    }
    if (!m) m = dlopen("libgame.so", RTLD_NOW | RTLD_LOCAL);
    if (!m) {
        char msg[512];
        snprintf(msg, sizeof(msg), "libgame.so could not be loaded:\n%s\n\nRebuild the APK from your disc image "
                 "(scripts/android_build.ps1).", dlerror());
        fatal(msg);
        return 0;
    }
    int (*attach)(const struct SrApi *, int) = (int (*)(const struct SrApi *, int))dlsym(m, "sr_game_attach");
    void (*reg)(void) = (void (*)(void))dlsym(m, "sr_game_register_all");
    extern int (*g_game_mods_hook)(CpuState *, uint32_t);
    g_game_mods_hook = (int (*)(CpuState *, uint32_t))dlsym(m, "sr_game_mods_hook");
    static struct SrApi api;
    api.mem = &g_mem; api.dbg = &g_sr_dbg; api.sched_on = &sr_sched_on; api.timeslice = &sr_timeslice;
    api.oor = sr_oor; api.lwl = sr_lwl; api.lwr = sr_lwr; api.swl = sr_swl; api.swr = sr_swr;
    api.vread = sr_vread; api.vwrite = sr_vwrite;
    api.vfpu_rcp = sr_vfpu_rcp; api.vfpu_rsqrt = sr_vfpu_rsqrt; api.vfpu_sqrt = sr_vfpu_sqrt;
    api.vfpu_sin = sr_vfpu_sin; api.vfpu_cos = sr_vfpu_cos; api.vfpu_exp2 = sr_vfpu_exp2; api.vfpu_ext = sr_vfpu_ext;
    api.reg = sr_register; api.dispatch = dispatch; api.begin_dbg = sr_begin_dbg; api.end_dbg = sr_end_dbg;
    api.func_hook = sr_func_hook; api.syscall = sr_syscall; api.yield = sr_yield;
    api.unimplemented = sr_unimplemented; api.toast = gui_toast;
    if (!attach || !reg || !attach(&api, SR_API_VERSION)) {
        fatal("libgame.so is from another version of the port. Rebuild the APK.");
        return 0;
    }
    reg();
    {
        extern uint8_t *g_patch_flags;
        uint8_t *(*pf)(void) = (uint8_t *(*)(void))dlsym(m, "sr_game_patch_flags");
        g_patch_flags = pf ? pf() : NULL;
    }
    return 1;
}

/* Last-resort crash report (the counterpart of driver.c's SEH filter): log the fault address and,
 * when it is inside the guest arena, the guest address, then re-raise with the default action so
 * Android still writes its tombstone. */
static void crash_handler(int sig, siginfo_t *si, void *uc) {
    const uint8_t *fa = (const uint8_t *)si->si_addr;
    char line[512];
    int n = snprintf(line, sizeof(line), "HOST CRASH: signal %d at %p", sig, (const void *)fa);
#if defined(__aarch64__)
    {   /* where: the faulting pc and the caller (lr), as library + offset (addr2line) */
        const ucontext_t *u = (const ucontext_t *)uc;
        const uintptr_t at[2] = { (uintptr_t)u->uc_mcontext.pc, (uintptr_t)u->uc_mcontext.regs[30] };
        for (int i = 0; i < 2; i++) {
            Dl_info di;
            if (dladdr((void *)at[i], &di) && di.dli_fname) {
                const char *b = strrchr(di.dli_fname, '/');
                n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %s+0x%lx (%s)", i ? "lr" : "pc", b ? b + 1 : di.dli_fname,
                              (unsigned long)(at[i] - (uintptr_t)di.dli_fbase), di.dli_sname ? di.dli_sname : "?");
            } else n += snprintf(line + n, sizeof(line) - (size_t)n, " %s %p", i ? "lr" : "pc", (void *)at[i]);
        }
    }
#else
    (void)uc;
#endif
    if (g_mem && fa >= g_mem - 0x04000000 && fa < g_mem + 0x04000000)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " (guest 0x%08x)", (uint32_t)(fa - g_mem) + 0x08000000u);
    __android_log_write(ANDROID_LOG_FATAL, TAG, line);
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_crash_handler(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    /* the guest threads run on fiber stacks; give the handler its own stack */
    static uint8_t altstack[64 * 1024];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof(altstack), .ss_flags = 0 };
    sigaltstack(&ss, NULL);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (unsigned i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) sigaction(sigs[i], &sa, NULL);
}

static int mkdirs(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; if (mkdir(tmp, 0775) != 0 && errno != EEXIST) return -1; *p = '/'; }
    return (mkdir(tmp, 0775) == 0 || errno == EEXIST) ? 0 : -1;
}

/* Copy one file from the APK's assets (SDL reads relative paths from there on Android) to the
 * current directory. Returns 0 on success. The copy goes to a .tmp and is renamed, so an
 * interrupted copy never leaves a truncated file behind. */
static int copy_asset(const char *rel) {
    size_t len = 0;
    void *data = SDL_LoadFile(rel, &len);
    if (!data) { fprintf(stderr, "asset %s: %s\n", rel, SDL_GetError()); return -1; }
    char dir[1024]; snprintf(dir, sizeof(dir), "%s", rel);
    char *sl = strrchr(dir, '/');
    if (sl) { *sl = 0; mkdirs(dir); }
    char tmp[1100]; snprintf(tmp, sizeof(tmp), "%s.tmp", rel);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = 0;
    SDL_free(data);
    if (!ok || rename(tmp, rel) != 0) { unlink(tmp); fprintf(stderr, "asset %s: write failed\n", rel); return -1; }
    return 0;
}

/* assets/t3b_assets.txt (written by the APK build) lists the files to unpack, one per line; the
 * first line is a build id. Unpack again only when the id changed. */
static int unpack_assets(void) {
    size_t len = 0;
    char *list = (char *)SDL_LoadFile("t3b_assets.txt", &len);
    if (!list) { fatal("t3b_assets.txt is missing from the APK."); return 0; }
    char *save = NULL, *id = strtok_r(list, "\r\n", &save);
    char have[128] = "";
    FILE *f = fopen("t3b_assets.id", "r");
    if (f) { if (!fgets(have, sizeof(have), f)) have[0] = 0; fclose(f); have[strcspn(have, "\r\n")] = 0; }
    if (id && !strcmp(have, id)) { SDL_free(list); return 1; }
    int ok = 1;
    for (char *l = strtok_r(NULL, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save))
        if (*l && copy_asset(l) != 0) ok = 0;
    if (ok && id && (f = fopen("t3b_assets.id", "w")) != NULL) { fprintf(f, "%s\n", id); fclose(f); }
    SDL_free(list);
    if (!ok) fatal("Could not unpack the game files from the APK (is the storage full?).");
    return ok;
}

/* The game, the GE and presentation all run on this one thread (the guest threads are fibers
 * on it). It is busy well under 100% (it waits for vblank and the GPU), so the scheduler keeps
 * it on a little core (A55: ~3x slower) and the game drops to under 20 fps. Pin it, and the
 * threads it creates, to the cores of the faster clusters. SR_CORES=all leaves it alone. */
static void pin_big_cores(void) {
    const char *e = getenv("SR_CORES");
    if (e && !strcmp(e, "all")) return;
    if (e && *e >= '0' && *e <= '9') {               /* SR_CORES=4,5: exactly these (tests: a
                                                      * mid-range phone's speed on one A78) */
        cpu_set_t set; CPU_ZERO(&set);
        for (const char *p = e; *p; ) {
            char *end; long c = strtol(p, &end, 10);
            if (end == p) break;
            if (c >= 0 && c < CPU_SETSIZE) CPU_SET(c, &set);
            p = *end ? end + 1 : end;
        }
        if (sched_setaffinity(0, sizeof(set), &set) == 0)
            __android_log_print(ANDROID_LOG_INFO, TAG, "game thread on cores %s (SR_CORES)", e);
        return;
    }
    long n = sysconf(_SC_NPROCESSORS_CONF);
    if (n <= 0 || n > CPU_SETSIZE) return;
    long maxf[CPU_SETSIZE] = {0}, lo = 0, hi = 0;
    for (long c = 0; c < n; c++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c);
        FILE *f = fopen(p, "r");
        if (f) { if (fscanf(f, "%ld", &maxf[c]) != 1) maxf[c] = 0; fclose(f); }
        if (maxf[c] && (!lo || maxf[c] < lo)) lo = maxf[c];
        if (maxf[c] > hi) hi = maxf[c];
    }
    if (!lo || lo == hi) return;                     /* one cluster: nothing to choose */
    cpu_set_t set; CPU_ZERO(&set);
    char list[128] = ""; size_t len = 0;
    for (long c = 0; c < n; c++)
        if (maxf[c] > lo) {
            CPU_SET(c, &set);
            len += (size_t)snprintf(list + len, sizeof(list) - len, "%s%ld", len ? "," : "", c);
            if (len >= sizeof(list)) len = sizeof(list) - 1;
        }
    if (sched_setaffinity(0, sizeof(set), &set) == 0)
        __android_log_print(ANDROID_LOG_INFO, TAG, "game thread on cores %s", list);
    else
        __android_log_print(ANDROID_LOG_WARN, TAG, "could not pin to cores %s (errno %d)", list, errno);
}

static int find_iso(char *out, size_t cap) {
    FILE *f = fopen("launch.cfg", "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (!strncmp(line, "iso=", 4) && access(line + 4, R_OK) == 0) { snprintf(out, cap, "%s", line + 4); fclose(f); return 1; }
        }
        fclose(f);
    }
    DIR *d = opendir(".");
    if (!d) return 0;
    struct dirent *e; int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n > 4 && !strcasecmp(e->d_name + n - 4, ".iso")) { snprintf(out, cap, "%s", e->d_name); found = 1; }
    }
    closedir(d);
    return found;
}

static void *read_abs_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)SDL_malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { SDL_free(buf); fclose(f); return NULL; }
    fclose(f);
    buf[sz] = 0;
    if (out_len) *out_len = (size_t)sz;
    return buf;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    const char *dir = SDL_GetAndroidExternalStoragePath();
    if (!dir || chdir(dir) != 0) {
        fatal("The app's storage folder is not available.");
        return 1;
    }
    freopen("run.err", "w", stderr);
    freopen("run.out", "w", stdout);
    setvbuf(stderr, NULL, _IONBF, 0);
    __android_log_print(ANDROID_LOG_INFO, TAG, "v%s, data in %s", SR_VERSION, dir);
    install_crash_handler();

    {   /* env.cfg: optional KEY=VALUE lines exported to the environment (the SR_* debug/tuning
           switches the desktop build reads from the shell); '#' starts a comment */
        FILE *ef = fopen("env.cfg", "r");
        char line[512];
        while (ef && fgets(line, sizeof(line), ef)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '=');
            if (line[0] == '#' || !eq || eq == line) continue;
            *eq = 0;
            setenv(line, eq + 1, 1);
            __android_log_print(ANDROID_LOG_INFO, TAG, "env %s=%s", line, eq + 1);
        }
        if (ef) fclose(ef);
    }
    pin_big_cores();

    if (!unpack_assets()) return 1;
    char iso[1024];
    if (!find_iso(iso, sizeof(iso))) {
        char msg[1400];
        snprintf(msg, sizeof(msg), "Your disc image of the game (.iso) was not found.\n\nCopy it to:\n%s", dir);
        fatal(msg);
        return 1;
    }
    setenv("PSP_ISO", iso, 1);
    __android_log_print(ANDROID_LOG_INFO, TAG, "disc image: %s", iso);

    /* image.bin: on -Publish builds, loaded from <filesDir>/game/ (built on the phone);
     * on PC builds, loaded from APK assets together with launch_apk.cfg. */
    size_t len = 0;
    uint8_t *img = NULL;
    uint32_t entry = 0;
    const char *in_dir = SDL_GetAndroidInternalStoragePath();
    if (in_dir) {
        char img_path[512], entry_path[512];
        snprintf(img_path, sizeof(img_path), "%s/game/image.bin", in_dir);
        snprintf(entry_path, sizeof(entry_path), "%s/game/launch_entry.txt", in_dir);
        if (access(img_path, R_OK) == 0 && access(entry_path, R_OK) == 0) {
            img = (uint8_t *)read_abs_file(img_path, &len);
            if (!img) { fatal("Could not read game/image.bin."); return 1; }
            char *cfg = (char *)read_abs_file(entry_path, NULL);
            if (cfg) {
                char *p = strstr(cfg, "entry=");
                if (p) entry = (uint32_t)strtoul(p + 6, NULL, 16);
                SDL_free(cfg);
            }
            if (!entry) { SDL_free(img); fatal("game/launch_entry.txt is invalid."); return 1; }
            __android_log_print(ANDROID_LOG_INFO, TAG, "loaded installed image from %s/game", in_dir);
        }
    }
    if (!img) {
        img = (uint8_t *)SDL_LoadFile("image.bin", &len);
        if (!img) { fatal("image.bin is missing."); return 1; }
        {   /* the entry point is written next to the APK assets list: entry=<hex> in launch.cfg in assets */
            size_t cl = 0;
            char *cfg = (char *)SDL_LoadFile("launch_apk.cfg", &cl);
            if (cfg) {
                char *p = strstr(cfg, "entry=");
                if (p) entry = (uint32_t)strtoul(p + 6, NULL, 16);
                SDL_free(cfg);
            }
        }
        if (!entry) { SDL_free(img); fatal("launch_apk.cfg (entry point) is missing from the APK."); return 1; }
    }
    sr_mem_init();
    sr_load_segment(GAME_BASE, img, (uint32_t)len);
    SDL_free(img);

    CpuState s;
    memset(&s, 0, sizeof(s));
    s.vfpuCtrl[0] = 0xe4;  /* SPREFIX = identity */
    s.vfpuCtrl[1] = 0xe4;  /* TPREFIX = identity */
    s.vfpuCtrl[2] = 0;     /* DPREFIX = none */
    s.pc = entry;          /* driver.c seeds r28=r4=r5=0 from init.trace: memset already did */

    if (!load_game()) return 2;
    if (!sr_lookup(entry)) { fatal("No recompiled function at the entry point."); return 2; }

    gui_init("The 3rd Birthday (Android port v" SR_VERSION ")");
    { extern void ctrlsrv_start(void); ctrlsrv_start(); }   /* SR_CTRL test channel (@t3bctrl) */
    sched_init(&s);
    sched_run(entry, s.r[4], s.r[5]);
    fprintf(stderr, "done (hit_hle=%d)\n", sr_hit_hle);
    return 0;
}
