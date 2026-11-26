/* SR_CTRL=<port>: a localhost line-protocol control channel for test drivers (tools/drive.py),
 * the port's counterpart of PPSSPP's WebSocket debugger, so one script can drive both and
 * compare them. Off unless SR_CTRL is set.
 *
 *   btn <hexmask> <frames>     hold PSP buttons for that many vblanks (OR'd with other input)
 *   stick <x> <y> <frames>     hold the left stick (0..255, 128 = centre)
 *   shot <path>                save the next presented frame as PNG at <path>
 *   shotseq <dir> <n>          save the next n presented frames (60 fps: real and in-between)
 *   read <hexaddr> <len>       guest memory as hex
 *   dump <hexaddr> <hexlen> <path>  guest memory as a raw file
 *   vcount                     vblanks so far
 * Each command gets one reply line ("ok ..." / "err ..."). */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#else
#include "win_compat.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "recomp.h"

static volatile LONG s_btn_mask, s_btn_left;          /* frames left */
static volatile LONG s_stick_xy = -1, s_stick_left, s_stick_new;   /* new: log when it reaches the game */
static volatile LONG64 s_vbl;                         /* vblank counter (sampled frames) */
volatile int g_drawlog_on = 0;                       /* "drawlog" (ge.c / gui.c) */
static volatile LONG s_presses;                       /* btn masks not yet seen by a modal dialog */

/* Modal dialogs (gui_dialog) read button presses here instead of from the game's pad. */
long long ctrlsrv_samples(void) { return (long long)s_vbl; }   /* shotseq names */
uint32_t ctrlsrv_take_presses(void) { return (uint32_t)InterlockedExchange(&s_presses, 0); }

/* Called once per controller sample (vblank). */
void ctrlsrv_apply(uint32_t *btn, uint8_t *lx, uint8_t *ly) {
    InterlockedIncrement64(&s_vbl);
    if (s_btn_left > 0) { *btn |= (uint32_t)s_btn_mask; InterlockedDecrement(&s_btn_left); }
    if (s_stick_left > 0 && s_stick_xy >= 0) {
        *lx = (uint8_t)((s_stick_xy >> 8) & 0xFF); *ly = (uint8_t)(s_stick_xy & 0xFF);
        if (InterlockedExchange(&s_stick_new, 0)) fprintf(stderr, "ctrl: stick %ld,%ld from sample %lld\n",
                                                          (long)((s_stick_xy >> 8) & 0xFF), (long)(s_stick_xy & 0xFF), (long long)s_vbl);
        InterlockedDecrement(&s_stick_left);
    }
}

#ifdef __ANDROID__
/* Android: the same channel on the abstract unix socket "t3bctrl" (no INTERNET permission);
 * from the PC: adb forward tcp:<port> localabstract:t3bctrl */
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <pthread.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define closesocket close
#endif

#if defined(_WIN32) || defined(__ANDROID__)
static void reply(SOCKET c, const char *s) { send(c, s, (int)strlen(s), 0); }

char g_ctrl_set_k[32]; float g_ctrl_set_v; int g_ctrl_set_pending;   /* "set" command (gui.c) */
static void handle(SOCKET c, char *line) {
    char cmd[16] = {0}, arg[300] = {0};
    unsigned long a = 0, b = 0, f = 0;
    char out[8300];
    if (sscanf(line, "%15s", cmd) != 1) { reply(c, "err empty\n"); return; }
    if (!strcmp(cmd, "btn") && sscanf(line, "%*s %lx %lu", &a, &f) == 2) {
        InterlockedExchange(&s_btn_mask, (LONG)a); InterlockedExchange(&s_btn_left, (LONG)f);
        InterlockedOr(&s_presses, (LONG)a);
        reply(c, "ok\n");
    } else if (!strcmp(cmd, "stick") && sscanf(line, "%*s %lu %lu %lu", &a, &b, &f) == 3) {
        InterlockedExchange(&s_stick_xy, (LONG)(((a & 0xFF) << 8) | (b & 0xFF)));
        InterlockedExchange(&s_stick_left, (LONG)f); InterlockedExchange(&s_stick_new, 1);
        reply(c, "ok\n");
    } else if (!strcmp(cmd, "shotseq") && sscanf(line, "%*s %299s %lu", arg, &a) == 2) {   /* test: every presented frame */
        extern void sdl3vk_shot_sequence(const char *, int);
        sdl3vk_shot_sequence(arg, (int)a);
        reply(c, "ok\n");
    } else if (!strcmp(cmd, "shot") && sscanf(line, "%*s %299[^\r\n]", arg) == 1) {
        extern void sdl3vk_request_screenshot_path(const char *);
        sdl3vk_request_screenshot_path(arg);
        reply(c, "ok\n");
    } else if (!strcmp(cmd, "read") && sscanf(line, "%*s %lx %lu", &a, &b) == 2 && b <= 4096) {
        int n = snprintf(out, sizeof out, "ok ");
        for (unsigned long i = 0; i < b; i++) n += snprintf(out + n, sizeof out - n, "%02x", MEM_R8((uint32_t)a + (uint32_t)i));
        snprintf(out + n, sizeof out - n, "\n");
        reply(c, out);
    } else if (!strcmp(cmd, "dump") && sscanf(line, "%*s %lx %lx %299[^\r\n]", &a, &b, arg) == 3) {   /* test: raw guest memory to a file */
        FILE *fo = fopen(arg, "wb");
        if (fo) { for (unsigned long i = 0; i < b; i += 4) { uint32_t w = MEM_R32((uint32_t)(a + i)); fwrite(&w, 4, 1, fo); } fclose(fo); }
        reply(c, fo ? "ok\n" : "err open\n");
    } else if (!strcmp(cmd, "osk")) {   /* test: open the host text input ("osk"), reply with the text */
        extern int sr_osk_input(const wchar_t *, const wchar_t *, wchar_t *, int);
        wchar_t res[64] = {0};
        int ok = sr_osk_input(L"Teste", L"Aya", res, 16);
        int n = snprintf(out, sizeof out, "ok %d ", ok);
        for (int i = 0; res[i] && n < (int)sizeof out - 8; i++) n += snprintf(out + n, sizeof out - n, "%04x ", (unsigned)res[i]);
        snprintf(out + n, sizeof out - n, "\n");
        reply(c, out);
    } else if (!strcmp(cmd, "mouse")) {   /* test: mouse camera motion "mouse <dx> <dy>" (pixels) */
        float dx = 0, dy = 0; sscanf(line, "%*s %f %f", &dx, &dy);
        extern void sdl3vk_mouse_test(float dx, float dy); sdl3vk_mouse_test(dx, dy); reply(c, "ok\n");
    } else if (!strcmp(cmd, "write") && sscanf(line, "%*s %lx %lx", &a, &b) == 2) {     /* test: one guest word */
        MEM_W32((uint32_t)a, (uint32_t)b); reply(c, "ok\n");
    } else if (!strcmp(cmd, "vmouse") && sscanf(line, "%*s %lu %lu", &a, &b) == 2) {   /* test: mouse button event */
        extern void sdl3vk_vmouse_button(int, int); sdl3vk_vmouse_button((int)a, (int)b); reply(c, "ok\n");
    } else if (!strcmp(cmd, "vbtn") && sscanf(line, "%*s %lu %lu", &a, &b) == 2) {   /* SR_VPAD: SDL gamepad button */
        extern void sdl3vk_vpad_button(int, int); sdl3vk_vpad_button((int)a, (int)b); reply(c, "ok\n");
    } else if (!strcmp(cmd, "vaxis") && sscanf(line, "%*s %lu %ld", &a, (long *)&b) == 2) {  /* SDL gamepad axis, -32768..32767 */
        extern void sdl3vk_vpad_axis(int, int); sdl3vk_vpad_axis((int)a, (int)(long)b); reply(c, "ok\n");
    } else if (!strcmp(cmd, "drawlog")) {   /* log every draw of the next whole frame (ge.c DRAW lines) */
        extern volatile int g_drawlog_on; g_drawlog_on = 2; reply(c, "ok\n");
    } else if (!strcmp(cmd, "set") && sscanf(line, "%*s %31s %f", g_ctrl_set_k, &g_ctrl_set_v) == 2) {
        /* test: a settings-panel change ("set res 4", "set fps 144"), applied on the game thread */
        __atomic_store_n(&g_ctrl_set_pending, 1, __ATOMIC_RELEASE); reply(c, "ok\n");
    } else if (!strcmp(cmd, "spec") && sscanf(line, "%*s %lu", &a) == 1) {   /* A/B: "spec 0" = full shader everywhere */
        extern volatile int g_spec_off; g_spec_off = a ? 0 : 1; reply(c, "ok\n");
    } else if (!strcmp(cmd, "glowtaps") && sscanf(line, "%*s %lu", &a) == 1) {   /* A/B: glow buffer reads per block */
        extern volatile int g_glow_taps; g_glow_taps = (a == 4 || a == 5) ? (int)a : 1; reply(c, "ok\n");
    } else if (!strcmp(cmd, "presasync") && sscanf(line, "%*s %lu", &a) == 1) {   /* A/B: flip thread presents */
        extern volatile int g_pres_async; g_pres_async = (int)a; reply(c, "ok\n");
    } else if (!strcmp(cmd, "vcount")) {
        snprintf(out, sizeof out, "ok %lld\n", (long long)s_vbl);
        reply(c, out);
    } else reply(c, "err bad command\n");
}

static DWORD WINAPI server(LPVOID p) {
    const int port = (int)(intptr_t)p;
#ifdef __ANDROID__
    SOCKET ls = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa = {0};
    sa.sun_family = AF_UNIX;
    static const char name[] = "t3bctrl";             /* abstract: sun_path[0] = 0 */
    memcpy(sa.sun_path + 1, name, sizeof(name) - 1);
    if (ls < 0 || bind(ls, (struct sockaddr *)&sa,
                       (socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof(name))) || listen(ls, 1)) {
        fprintf(stderr, "ctrl: cannot listen on @t3bctrl (SR_CTRL=%d)\n", port); return 0;
    }
    fprintf(stderr, "ctrl: listening on @t3bctrl (adb forward tcp:%d localabstract:t3bctrl)\n", port);
#else
    WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET; sa.sin_port = htons((u_short)port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 1)) {
        fprintf(stderr, "ctrl: cannot listen on 127.0.0.1:%d\n", port); return 0;
    }
    fprintf(stderr, "ctrl: listening on 127.0.0.1:%d\n", port);
#endif
    for (;;) {
        SOCKET c = accept(ls, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        char buf[1024]; int len = 0;
        for (;;) {
            int r = recv(c, buf + len, (int)sizeof(buf) - 1 - len, 0);
            if (r <= 0) break;
            len += r; buf[len] = 0;
            char *nl;
            while ((nl = strchr(buf, '\n'))) {
                *nl = 0; handle(c, buf);
                len -= (int)(nl + 1 - buf); memmove(buf, nl + 1, (size_t)len + 1);
            }
            if (len >= (int)sizeof(buf) - 1) len = 0;
        }
        closesocket(c);
    }
}
#endif

void ctrlsrv_start(void) {
#ifdef _WIN32
    const char *e = getenv("SR_CTRL");
    if (!e || !atoi(e)) return;
    CreateThread(NULL, 0, server, (LPVOID)(intptr_t)atoi(e), 0, NULL);
#elif defined(__ANDROID__)
    const char *e = getenv("SR_CTRL");
    if (!e || !atoi(e)) return;
    pthread_t t;
    if (pthread_create(&t, NULL, (void *(*)(void *))server, (void *)(intptr_t)atoi(e)) == 0) pthread_detach(t);
#endif
}
