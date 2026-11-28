/* Interactive front-end: a real window that shows the game's framebuffer and feeds the keyboard
 * to sceCtrl, so the recompiled game runs like a normal app (watch the intro, press START, play).
 *
 * Win32/GDI only (no external deps): a top-level window, a 32-bit DIB the PSP 16/32-bit
 * framebuffer is converted into each frame, and GetAsyncKeyState mapped to the PSP pad. The game
 * loop drives presentation: sceDisplaySetFrameBuf calls gui_present(), which also pumps the window
 * message queue and samples the keyboard. */

#define _CRT_SECURE_NO_WARNINGS
#include "recomp.h"
#include "game_addrs.h"
#ifdef SR_SDL3VK
#include "gpu_sdl3vk/sdl3vk.h"
#include "gpu_sdl3vk/ge_gpu.h"
#endif

#ifdef _WIN32
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#else
#include "win_compat.h"
#endif

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
/* Left stick setting id: kept out of recomp.h, which is part of the kit (a change there would
 * make every player prepare the game again). */
#ifndef SR_TS_ANALOG_MOVE
#define SR_TS_ANALOG_MOVE (SR_TS_FREE_AIM + 1)
#endif

#define PSP_W 480
#define PSP_H 272

static int      s_on = 0;
static int      s_sdl3 = 0;            /* SDL3+Vulkan presenter active (src/rt/gpu_sdl3vk) */
#ifdef _WIN32
static HWND     s_hwnd;
static BITMAPINFO s_bmi;
#endif
static uint32_t *s_px;                 /* PSP_W*PSP_H BGRA for StretchDIBits */
static uint32_t s_buttons = 0;
static uint8_t  s_lx = 128, s_ly = 128;     /* live left-stick, latched each present */
static float    s_rx = 0.0f, s_ry = 0.0f;     /* live right stick (-1..1), latched each present */
static int      s_pad_present = 0;               /* a controller is currently connected */
static LARGE_INTEGER s_freq, s_last;   /* frame pacing to ~60 Hz */

#ifdef _WIN32
/* PSP button bits (sceCtrl): SELECT 0x1, START 0x8, UP 0x10, RIGHT 0x20, DOWN 0x40, LEFT 0x80,
 * LTRIG 0x100, RTRIG 0x200, TRIANGLE 0x1000, CIRCLE 0x2000, CROSS 0x4000, SQUARE 0x8000. */
static uint32_t read_keys(void) {
    uint32_t b = 0;
    #define K(vk,bit) do { if (GetAsyncKeyState(vk) & 0x8000) b |= (bit); } while (0)
    K(VK_RETURN, 0x0008);              /* Enter  -> START  */
    K(VK_RSHIFT, 0x0001); K(VK_LSHIFT, 0x0001); /* Shift -> SELECT */
    K('X', 0x4000);                    /* X -> CROSS   (confirm) */
    K('Z', 0x2000);                    /* Z -> CIRCLE  (back)    */
    K('A', 0x8000);                    /* A -> SQUARE  */
    K('S', 0x1000);                    /* S -> TRIANGLE */
    K('Q', 0x0100);                    /* Q -> L */
    K('W', 0x0200);                    /* W -> R */
    K(VK_UP, 0x0010); K(VK_DOWN, 0x0040); K(VK_LEFT, 0x0080); K(VK_RIGHT, 0x0020);
    #undef K
    return b;
}

/* ---- Gamepad support (XInput + DirectInput) ---------------------------------------------------
 * Generic controller support without external deps. XInput (loaded dynamically) covers Xbox pads
 * and the many third-party / PS-style pads that present an XInput interface (incl. PS4 via Steam
 * Input or DS4Windows). DirectInput covers a DualShock 4 / generic HID gamepad connected directly.
 * Both feed the same PSP pad mask plus the analog left stick (Lx/Ly, 0..255, 128=centre). */

/* XInput (dynamically loaded so we don't hard-depend on a specific xinput*.dll at link time). */
typedef struct { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XIGAMEPAD;
typedef struct { DWORD dwPacketNumber; XIGAMEPAD Gamepad; } XISTATE;
typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD, XISTATE *);
static PFN_XInputGetState s_xiGetState;

static IDirectInput8A     *s_di;
static IDirectInputDevice8A *s_dijoy;

static BOOL CALLBACK di_enum_cb(const DIDEVICEINSTANCEA *inst, void *ctx) {
    (void)ctx;
    if (FAILED(IDirectInput8_CreateDevice(s_di, &inst->guidInstance, &s_dijoy, NULL)))
        return DIENUM_CONTINUE;
    return DIENUM_STOP;   /* take the first attached game controller */
}

static void pad_init(void) {
    const char *dll[3] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (int i = 0; i < 3 && !s_xiGetState; i++) {
        HMODULE h = LoadLibraryA(dll[i]);
        if (h) s_xiGetState = (PFN_XInputGetState)(void *)GetProcAddress(h, "XInputGetState");
    }
    if (SUCCEEDED(DirectInput8Create(GetModuleHandleA(0), DIRECTINPUT_VERSION, &IID_IDirectInput8A,
                                     (void **)&s_di, NULL))) {
        IDirectInput8_EnumDevices(s_di, DI8DEVCLASS_GAMECTRL, di_enum_cb, NULL, DIEDFL_ATTACHEDONLY);
        if (s_dijoy) {
            IDirectInputDevice8_SetDataFormat(s_dijoy, &c_dfDIJoystick2);
            IDirectInputDevice8_SetCooperativeLevel(s_dijoy, s_hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
            /* Normalise the main axes to 0..65535 so centre is ~32767. */
            for (int axis = 0; axis < 2; axis++) {
                DIPROPRANGE pr; pr.diph.dwSize = sizeof(pr); pr.diph.dwHeaderSize = sizeof(pr.diph);
                pr.diph.dwObj = (DWORD)(axis == 0 ? DIJOFS_X : DIJOFS_Y); pr.diph.dwHow = DIPH_BYOFFSET;
                pr.lMin = 0; pr.lMax = 65535;
                IDirectInputDevice8_SetProperty(s_dijoy, DIPROP_RANGE, &pr.diph);
            }
            IDirectInputDevice8_Acquire(s_dijoy);
        }
    }
    fprintf(stderr, "pad_init: XInput=%s DirectInput=%s\n",
            s_xiGetState ? "ok" : "none", s_dijoy ? "ok" : "none");
}

static uint8_t axis_to_psp(int centred /* -32768..32767 */, int deadzone) {
    if (centred > -deadzone && centred < deadzone) return 128;
    int u = (centred + 32768) * 255 / 65535;
    return (uint8_t)(u < 0 ? 0 : u > 255 ? 255 : u);
}

/* Poll connected pads. Returns the PSP button mask and (via lx/ly) the analog left stick. */
static uint32_t read_pad(uint8_t *lx, uint8_t *ly) {
    uint32_t b = 0; int have_stick = 0; int present = 0;
    if (s_xiGetState) {
        XISTATE st;
        if (s_xiGetState(0, &st) == 0 /* ERROR_SUCCESS */) {
            present = 1;
            WORD w = st.Gamepad.wButtons;
            if (w & 0x1000) b |= 0x4000;   /* A -> CROSS    */
            if (w & 0x2000) b |= 0x2000;   /* B -> CIRCLE   */
            if (w & 0x4000) b |= 0x8000;   /* X -> SQUARE   */
            if (w & 0x8000) b |= 0x1000;   /* Y -> TRIANGLE */
            if (w & 0x0010) b |= 0x0008;   /* Start -> START  */
            if (w & 0x0020) b |= 0x0001;   /* Back  -> SELECT */
            if (w & 0x0100) b |= 0x0100;   /* LB -> L */
            if (w & 0x0200) b |= 0x0200;   /* RB -> R */
            if (st.Gamepad.bLeftTrigger  > 64) b |= 0x0100;
            if (st.Gamepad.bRightTrigger > 64) b |= 0x0200;
            if (w & 0x0001) b |= 0x0010;   /* DPad up    */
            if (w & 0x0002) b |= 0x0040;   /* DPad down  */
            if (w & 0x0004) b |= 0x0080;   /* DPad left  */
            if (w & 0x0008) b |= 0x0020;   /* DPad right */
            *lx = axis_to_psp(st.Gamepad.sThumbLX, 7849);
            *ly = axis_to_psp(-st.Gamepad.sThumbLY, 7849);   /* PSP Y: up=0, down=255 */
            have_stick = 1;
        }
    }
    if (s_dijoy) {
        DIJOYSTATE2 js;
        HRESULT hr = IDirectInputDevice8_Poll(s_dijoy);
        if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) IDirectInputDevice8_Acquire(s_dijoy);
        if (SUCCEEDED(IDirectInputDevice8_GetDeviceState(s_dijoy, sizeof(js), &js))) {
            present = 1;
            const unsigned char *bt = js.rgbButtons;     /* DualShock4 / generic HID order */
            if (bt[1] & 0x80) b |= 0x4000;   /* Cross    -> CROSS    */
            if (bt[2] & 0x80) b |= 0x2000;   /* Circle   -> CIRCLE   */
            if (bt[0] & 0x80) b |= 0x8000;   /* Square   -> SQUARE   */
            if (bt[3] & 0x80) b |= 0x1000;   /* Triangle -> TRIANGLE */
            if (bt[4] & 0x80) b |= 0x0100;   /* L1 -> L */
            if (bt[5] & 0x80) b |= 0x0200;   /* R1 -> R */
            if (bt[6] & 0x80) b |= 0x0100;   /* L2 -> L */
            if (bt[7] & 0x80) b |= 0x0200;   /* R2 -> R */
            if (bt[8] & 0x80) b |= 0x0001;   /* Share/Select -> SELECT */
            if (bt[9] & 0x80) b |= 0x0008;   /* Options/Start -> START */
            DWORD pov = js.rgdwPOV[0];
            if ((pov & 0xFFFF) != 0xFFFF) {  /* hat: centidegrees, 0=up clockwise */
                if (pov > 27000 || pov < 9000)  b |= 0x0010;   /* up    */
                if (pov > 9000  && pov < 27000) b |= 0x0040;   /* down  */
                if (pov > 18000)                 b |= 0x0080;   /* left  */
                if (pov > 0 && pov < 18000)      b |= 0x0020;   /* right */
            }
            if (!have_stick) {               /* prefer XInput stick if both present */
                *lx = axis_to_psp((int)js.lX - 32768, 6000);
                *ly = axis_to_psp((int)js.lY - 32768, 6000);
            }
        }
    }
    s_pad_present = present;
    return b;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE || m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { PostQuitMessage(0); return 0; }
    return DefWindowProc(h, m, w, l);
}
#endif

void gui_init(const char *title) {
#ifdef SR_SDL3VK
    /* SDL3+Vulkan presenter (src/rt/gpu_sdl3vk, Phase 0): default in this build;
     * SR_VIDEO=gdi falls back to the classic Win32/GDI window below. */
    {
        const char *v = getenv("SR_VIDEO");
        if (!v || strcmp(v, "gdi") != 0) {
            if (sdl3vk_init(title)) {
                s_sdl3 = 1;
                { extern void sr_update_check_start(void); sr_update_check_start(); }
                s_px = (uint32_t *)calloc(PSP_W * PSP_H, 4);
                QueryPerformanceFrequency(&s_freq);
                QueryPerformanceCounter(&s_last);
                s_on = 1;
                if (getenv("SR_TOAST_TEST")) sdl3vk_toast(getenv("SR_TOAST_TEST"), 60000);
                /* GPU rasterizer: captures GE triangles/sprites and renders them with Vulkan.
                 * On by default; SR_GPU_GE=0 selects the software rasterizer in ge.c, which
                 * costs ~17 ms of host time per frame in this game and halves movie speed. */
                {
                    const char *gge = getenv("SR_GPU_GE");
                    if (!gge || !gge[0] || strcmp(gge, "0") != 0) {
                        if (!gegpu_init())
                            fprintf(stderr, "gui_init: GPU GE init failed; software GE active\n");
                    }
                }
                return;
            }
            fprintf(stderr, "gui_init: SDL3/Vulkan init failed; falling back to GDI\n");
        }
    }
#endif
#ifdef _WIN32
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(0);
    wc.lpszClassName = "psp_recomp";
    wc.hCursor = LoadCursor(0, IDC_ARROW);
    RegisterClassA(&wc);
    RECT r = {0, 0, PSP_W * 2, PSP_H * 2};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    s_hwnd = CreateWindowA("psp_recomp", title ? title : "PSP Recomp",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
        r.right - r.left, r.bottom - r.top, 0, 0, GetModuleHandleA(0), 0);
    s_px = (uint32_t *)malloc(PSP_W * PSP_H * 4);
    s_bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    s_bmi.bmiHeader.biWidth = PSP_W;
    s_bmi.bmiHeader.biHeight = -PSP_H;          /* top-down */
    s_bmi.bmiHeader.biPlanes = 1;
    s_bmi.bmiHeader.biBitCount = 32;
    s_bmi.bmiHeader.biCompression = BI_RGB;
    QueryPerformanceFrequency(&s_freq);
    QueryPerformanceCounter(&s_last);
    s_on = 1;
    pad_init();                            /* XInput / DirectInput controllers */
#else
    fprintf(stderr, "gui_init: GDI fallback not supported on Android\n");
#endif
}

int gui_on(void) { return s_on; }
uint32_t gui_buttons(void) { return s_buttons; }
void gui_analog(uint8_t *lx, uint8_t *ly) { if (lx) *lx = s_lx; if (ly) *ly = s_ly; }
void gui_rstick(float *rx, float *ry) { if (rx) *rx = s_rx; if (ry) *ry = s_ry; }
void gui_mouse_look(float *yaw, float *pitch) {
    *yaw = *pitch = 0.0f;
#ifdef SR_SDL3VK
    if (s_sdl3) sdl3vk_mouse_look(yaw, pitch);
#endif
}
void gui_toast(const char *msg) {
    fprintf(stderr, "toast: %s\n", msg);
#ifdef SR_SDL3VK
    if (s_sdl3) sdl3vk_toast(msg, 3000);
#endif
}
int gui_cfg_get(const char *key, int def) {
#ifdef SR_SDL3VK
    if (s_sdl3) return sdl3vk_cfg_get(key, def);
#endif
    return def;
}
int gui_cam_reset(void) {
#ifdef SR_SDL3VK
    if (s_sdl3) return sdl3vk_cam_reset();
#endif
    return 0;
}
int gui_sens_steps(void) {
#ifdef SR_SDL3VK
    if (s_sdl3) return sdl3vk_sens_steps();
#endif
    return 0;
}
int gui_pad_present(void) { return s_pad_present; }

/* Present a framebuffer at guest address fbaddr. fmt: 0=5650, 1=5551, 2=4444, 3=8888.
 * stride is in pixels (PSP buffer width, typically 512). */
/* Convert the guest framebuffer to the BGRA words both presenters consume. */
static void convert_fb(uint32_t fbaddr, int fmt, uint32_t stride) {
    for (int y = 0; y < PSP_H; y++) {
        for (int x = 0; x < PSP_W; x++) {
            uint32_t i = (uint32_t)(y * (int)stride + x);
            int rr, gg, bb;
            if (fmt == 3) {
                uint32_t p = sr_r32(fbaddr + i * 4);
                rr = p & 0xFF; gg = (p >> 8) & 0xFF; bb = (p >> 16) & 0xFF;
            } else {
                uint16_t p = sr_r16(fbaddr + i * 2);
                if (fmt == 1) {            /* 5551 */
                    rr = (p & 0x1F) << 3; gg = ((p >> 5) & 0x1F) << 3; bb = ((p >> 10) & 0x1F) << 3;
                } else if (fmt == 2) {     /* 4444 */
                    rr = (p & 0xF) << 4; gg = ((p >> 4) & 0xF) << 4; bb = ((p >> 8) & 0xF) << 4;
                } else {                   /* 5650 */
                    rr = (p & 0x1F) << 3; gg = ((p >> 5) & 0x3F) << 2; bb = ((p >> 11) & 0x1F) << 3;
                }
            }
            s_px[y * PSP_W + x] = ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
        }
    }
}

static uint32_t s_last_fb, s_last_stride = 512; static int s_last_fmt = 3, s_last_ok = 0;

#ifdef SR_SDL3VK
/* ---- frame interpolation presentation (see gui_present) ---------------------------------- */
static int      s_fi_phase = 0;         /* 1: in-between frame due, 2: the held real frame due */
static int      s_hfr = 0;              /* high refresh rate presenter in use (gui_present) */
static int      s_hfr_cap = 99;         /* in-between frames + 1 the device keeps up with (hfr_adapt) */
static void    *s_fi_img = NULL;
static uint32_t s_fi_fb = 0, s_fi_stride = 0;
static int      s_fi_fmt = 0;

static double adapt_now(void);
static void maybe_open_menu(uint32_t fbaddr, int fmt, uint32_t stride);
static void latch_input(void);

static void fi_show_held(void) {
    int shown = 1;
    if (s_fi_phase == 1) shown = gegpu_present_interp(s_fi_img);
    if (shown != 0) {
        shown = gegpu_present(s_fi_fb, s_fi_fmt, s_fi_stride);
        if (shown < 0) { convert_fb(s_fi_fb, s_fi_fmt, s_fi_stride); shown = sdl3vk_present_rgba(s_px); }
    }
    s_fi_phase = 0;
    if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
}
#endif

/* Called by the scheduler on every vblank. */
void gui_vblank(void) {
    { extern void sr_mods_vblank(void); sr_mods_vblank(); }   /* data mods: memory patches */
    { extern void sr_cheats_vblank(void); sr_cheats_vblank(); }   /* Esc menu > Cheats */
#ifdef SR_SDL3VK
    if (!s_on || !s_sdl3) return;
    extern int sched_fast_forward(void);
    const int ff = sched_fast_forward();
    if (ff) s_fi_phase = 0;
    /* Before the first flip or on static screens (e.g. boot autosave notice) gui_present() does
     * not run: pump SDL input here (~60 Hz cap during fast-forward) and open the menu if asked. */
    int pumped = 0;
    if (!s_fi_phase) {
        static double next_ff_pump = 0.0;
        const double now_s = ff ? adapt_now() : 0.0;
        if (!ff || now_s >= next_ff_pump) {
            if (ff) next_ff_pump = now_s + 0.016;
            if (!sdl3vk_pump()) { sdl3vk_shutdown(); _Exit(0); }
            pumped = 1;
        }
    }
    if (s_fi_phase) {
        /* SR_FI_SHOT=n: save the real frame before the n-th in-between frame, that frame and the
         * real frame after it as screenshots (checking the interpolation) */
        {
            static long at = -2, n = 0;
            static int on_move = 0;
            if (at == -2) {
                const char *e = getenv("SR_FI_SHOT");
                at = e ? atol(e) : -1;
                on_move = e && !strcmp(e, "move");     /* SR_FI_SHOT=move: while Aya walks */
            }
            if (on_move && at == 0 && sr_twinstick_setting(SR_TS_MOVING) != 0.0f && s_fi_phase == 2) {
                static int seen = 0;
                if (++seen == 20) at = n + 2;           /* well into the walk, not its first step */
            }
            /* SR_FI_SHOT=turn: the first in-between frame while the camera is turning */
            if (at == 0 && sr_twinstick_setting(SR_TS_TURNING) != 0.0f && s_fi_phase == 2) at = n + 2;
            if (at > 0 && ((s_fi_phase == 2 && (n == at - 1 || n == at)) || (s_fi_phase == 1 && n + 1 == at)))
                sdl3vk_request_screenshot();
            if (s_fi_phase == 1) n++;
        }
        int shown;
        if (s_fi_phase == 1) {
            shown = gegpu_present_interp(s_fi_img);
            s_fi_phase = 2;
        } else {
            shown = gegpu_present(s_fi_fb, s_fi_fmt, s_fi_stride);
            if (shown < 0) { convert_fb(s_fi_fb, s_fi_fmt, s_fi_stride); shown = sdl3vk_present_rgba(s_px); }
            s_fi_phase = 0;
        }
        if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
        pumped = 1;
    }
    if (pumped) {
        maybe_open_menu(s_last_ok ? s_last_fb : 0, s_last_ok ? s_last_fmt : 3, s_last_ok ? s_last_stride : 512);
        latch_input();
    }
#endif
}

#ifdef SR_SDL3VK
/* ---- in-game settings menu (Esc, or Back+Start on a controller) --------------------------
 * The game is paused while it is open: this loop keeps re-presenting the last frame with the
 * menu drawn over it and only returns when the menu closes. */
static int s_input_block = 0;

/* Controls page: every action with two keys and a controller button. Left/Right picks the
 * column, Enter / A waits for the new key, mouse button or controller button, Delete / X(pad)
 * clears, Esc goes back. */
static void controls_run(uint32_t fbaddr, int fmt, uint32_t stride) {
    enum { VIS = 10 };
    const int nb = sdl3vk_bind_count(), no = sdl3vk_input_opt_count();
    const int n = nb + no, rows = n + 2;               /* bindings, options, "Reset to defaults", "Back" */
    int cur = 0, col = 0, top = 0;
    for (;;) {
        if (cur < top) top = cur;
        if (cur >= top + VIS) top = cur - VIS + 1;
        char buf[16][96]; const char *lines[16]; int k = 0, selline = 2;
        const int cap = sdl3vk_bind_capturing();
        snprintf(buf[k++], 96, "Controls");
        snprintf(buf[k++], 96, "Action\tKey / mouse\tKey / mouse\tController");
        for (int r = top; r < rows && r < top + VIS; r++) {
            if (r == cur) selline = k;
            if (r == n) { snprintf(buf[k++], 96, "Reset to defaults"); continue; }
            if (r == n + 1) { snprintf(buf[k++], 96, "Back"); continue; }
            if (r >= nb) { sdl3vk_input_opt_text(r - nb, buf[k++], 96); continue; }
            char c[3][40];
            for (int j = 0; j < 3; j++) {
                char t[32]; sdl3vk_bind_text(r, j, t, sizeof(t));
                if (r == cur && j == col) snprintf(c[j], 40, cap ? "[ press... ]" : "[ %s ]", t[0] ? t : "-");
                else snprintf(c[j], 40, "%s", t[0] ? t : "-");
            }
            snprintf(buf[k++], 96, "%s\t%s\t%s\t%s", sdl3vk_bind_label(r), c[0], c[1], c[2]);
        }
        snprintf(buf[k++], 96, " ");
        snprintf(buf[k++], 96, cap ? (col < 2 ? "Press the new key or mouse button   (Esc: cancel)"
                                              : "Press the new controller button   (Guide: cancel)")
                                   : "Enter / A: change     Delete / X: clear     Esc / B: back");
        for (int i = 0; i < k; i++) lines[i] = buf[i];
        sdl3vk_menu_show(lines, k, selline);
        int shown = gegpu_present(fbaddr, fmt, stride);
        if (shown < 0) shown = sdl3vk_present_rgba(s_px);
        if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
        const int ev = sdl3vk_menu_events();
        if (!cap) {
            if (ev & (SDL3VK_MENU_TOGGLE | SDL3VK_MENU_BACK)) break;
            if (ev & SDL3VK_MENU_UP)    cur = cur > 0 ? cur - 1 : rows - 1;
            if (ev & SDL3VK_MENU_DOWN)  cur = cur < rows - 1 ? cur + 1 : 0;
            const int opt = cur >= nb && cur < n;
            if (opt && (ev & (SDL3VK_MENU_LEFT | SDL3VK_MENU_RIGHT | SDL3VK_MENU_OK)))
                sdl3vk_input_opt_change(cur - nb, (ev & SDL3VK_MENU_LEFT) ? -1 : 1);
            else {
                if (ev & SDL3VK_MENU_LEFT)  col = col > 0 ? col - 1 : 2;
                if (ev & SDL3VK_MENU_RIGHT) col = col < 2 ? col + 1 : 0;
                if (ev & SDL3VK_MENU_OK) {
                    if (cur == n) sdl3vk_bind_reset();
                    else if (cur == n + 1) break;
                    else sdl3vk_bind_capture(cur, col);
                }
            }
            if ((ev & SDL3VK_MENU_CLEAR) && cur < nb) sdl3vk_bind_clear(cur, col);
        }
        Sleep(15);
    }
    (void)sdl3vk_menu_events();
}

/* Cheats page (cheats.c): each cheat on/off, saved in cheats.cfg. */
static void cheats_run(uint32_t fbaddr, int fmt, uint32_t stride) {
    extern int sr_cheat_count(void); extern void sr_cheat_text(int, char *, int);
    extern void sr_cheat_toggle(int); extern void sr_cheats_all_off(void);
    const int n = sr_cheat_count(), rows = n + 2;      /* cheats, "All off", "Back" */
    int cur = 0;
    for (;;) {
        char buf[16][96]; const char *lines[16]; int k = 0, selline = 1;
        snprintf(buf[k++], 96, "Cheats");
        for (int r = 0; r < rows; r++) {
            if (r == cur) selline = k;
            if (r < n) sr_cheat_text(r, buf[k++], 96);
            else snprintf(buf[k++], 96, r == n ? "All off" : "Back");
        }
        snprintf(buf[k++], 96, " ");
        snprintf(buf[k++], 96, "They stay on until you switch them off (cheats.cfg).");
        snprintf(buf[k++], 96, "Enter / A: on / off     Esc / B: back");
        for (int i = 0; i < k; i++) lines[i] = buf[i];
        sdl3vk_menu_show(lines, k, selline);
        int shown = gegpu_present(fbaddr, fmt, stride);
        if (shown < 0) shown = sdl3vk_present_rgba(s_px);
        if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
        const int ev = sdl3vk_menu_events();
        if (ev & (SDL3VK_MENU_TOGGLE | SDL3VK_MENU_BACK)) break;
        if (ev & SDL3VK_MENU_UP)   cur = cur > 0 ? cur - 1 : rows - 1;
        if (ev & SDL3VK_MENU_DOWN) cur = cur < rows - 1 ? cur + 1 : 0;
        if (ev & (SDL3VK_MENU_OK | SDL3VK_MENU_LEFT | SDL3VK_MENU_RIGHT)) {
            if (cur < n) sr_cheat_toggle(cur);
            else if (cur == n) { if (ev & SDL3VK_MENU_OK) sr_cheats_all_off(); }
            else if (ev & SDL3VK_MENU_OK) break;
        }
        Sleep(15);
    }
    (void)sdl3vk_menu_events();
}

/* Ask the display for the frame rate in use (Android: a display mode of that rate; 60 when
 * in-between frames are off, which also paces 30 fps evenly). */
static void adapt_reset(void);
static void adapt_hold(double secs);
static void display_refresh_apply(void) {
    adapt_reset();
#ifdef __ANDROID__
    extern void sa_set_refresh(int hz);
    const int hz = gegpu_interp_enabled() ? sdl3vk_refresh_cfg() : 60;
    fprintf(stderr, "display: asking for %d Hz (0 = highest)\n", hz);
    sa_set_refresh(hz);
#endif
}

/* Resolution setting: saved, and applied right away (targets are re-made at the new size). */
static void apply_render_scale(int v) {
    sdl3vk_pq_wait(-1);
    sdl3vk_set_render_scale_cfg(v);
    gegpu_set_scale(sdl3vk_rescale());
    adapt_reset();
}

static void menu_run(uint32_t fbaddr, int fmt, uint32_t stride) {
    enum { M_RESUME = 1, M_CONTROLS, M_CHEATS, M_CAMSTYLE, M_FREEAIM, M_ANALOG, M_SPEED, M_INVX, M_INVY, M_RECENTER, M_RES, M_WIDE, M_FPS, M_SHOWFPS, M_GLOW, M_TEXFILT, M_UIFILT, M_UPSCALE, M_PROMPTS, M_INTRO, M_UPDATE, M_FULL, M_SHOT, M_QUIT, M_COUNT };
    int sel = M_RESUME;
    for (;;) {
        char buf[M_COUNT + 1][96];
        const char *lines[M_COUNT + 1];
        const int cfg_scale = sdl3vk_render_scale_cfg();
        {   extern const char *sr_version(void); extern const char *sr_update_available(void);
            const char *up = sr_update_available();
            if (up) snprintf(buf[0], 96, "Settings  (paused)   v%s  -  %s available", sr_version(), up);
            else snprintf(buf[0], 96, "Settings  (game paused)   v%s", sr_version()); }
        snprintf(buf[M_RESUME], 96, "Resume");
        snprintf(buf[M_CONTROLS], 96, "Controls...");
        snprintf(buf[M_CHEATS], 96, "Cheats...");
        {   static const char *const cs[3] = { "Classic (orbit, returns behind Aya)", "Modern (over the shoulder, free look)",
                                               "Centred (Aya in the middle, free look)" };
            snprintf(buf[M_CAMSTYLE], 96, "Camera style:  %s", cs[(int)sr_twinstick_setting(SR_TS_STYLE) % 3]); }
        snprintf(buf[M_FREEAIM], 96, "Free aim (mouse / right stick while aiming):  %s", sr_twinstick_setting(SR_TS_FREE_AIM) != 0.0f ? "On" : "Off");
        snprintf(buf[M_ANALOG], 96, "Left stick:  %s", sr_twinstick_setting(SR_TS_ANALOG_MOVE) != 0.0f ? "Full analog (runs where you point)" : "Original (runs straight within ~35 deg)");
        snprintf(buf[M_SPEED], 96, "Camera speed:  %.2f", sr_twinstick_setting(SR_TS_SENSITIVITY));
        snprintf(buf[M_INVX], 96, "Invert camera left/right:  %s", sr_twinstick_setting(SR_TS_INVERT_X) != 0.0f ? "On" : "Off");
        snprintf(buf[M_INVY], 96, "Invert camera up/down:  %s", sr_twinstick_setting(SR_TS_INVERT_Y) != 0.0f ? "On" : "Off");
        snprintf(buf[M_RECENTER], 96, "Camera returns behind Aya:  %s", sr_twinstick_setting(SR_TS_RECENTER) != 0.0f ? "On" : "Off");
        const char *restart = "";                  /* applied live (apply_render_scale) */
        if (cfg_scale <= 0)
            snprintf(buf[M_RES], 96, "Resolution:  Auto  (now %dx)%s", sdl3vk_render_scale(), restart);
        else
            snprintf(buf[M_RES], 96, "Resolution:  %dx  (%dx%d)%s", cfg_scale, 480 * cfg_scale, 272 * cfg_scale, restart);
        snprintf(buf[M_WIDE], 96, "Aspect ratio:  %s", sdl3vk_cfg_get("widescreen", 0) ? "Fill the window (wider view)" : "Original");
        snprintf(buf[M_FPS], 96, "Frame rate:  %s", gegpu_interp_enabled() ? "60 (smooth)" : "30 (original)");
        snprintf(buf[M_INTRO], 96, "Skip intro at start:  %s", sdl3vk_cfg_get("skip_intro", 0) ? "On" : "Off");
        snprintf(buf[M_GLOW], 96, "Glow effect (bloom):  %s", sdl3vk_glow() ? "On (original)" : "Off");
        {   static const char *const fn[3] = { "As the game sets it", "Sharp (nearest)", "Smooth (bilinear)" };
            snprintf(buf[M_TEXFILT], 96, "Texture filtering (3D):  %s", fn[sdl3vk_cfg_get("tex_filter", 0) % 3]);
            snprintf(buf[M_UIFILT], 96, "Texture filtering (HUD / menus):  %s", fn[sdl3vk_cfg_get("ui_filter", 0) % 3]);
            const int up = sdl3vk_cfg_get("tex_upscale", 1);
            if (up >= 2 && up <= 4) snprintf(buf[M_UPSCALE], 96, "Texture upscaling:  %dx (xBRZ)", up);
            else snprintf(buf[M_UPSCALE], 96, "Texture upscaling:  Off"); }
        snprintf(buf[M_PROMPTS], 96, "Button prompts:  %s", sdl3vk_cfg_get("button_prompts", 0) ? "Xbox" : "PSP (original)");
        snprintf(buf[M_SHOWFPS], 96, "Show FPS counter:  %s", sdl3vk_show_fps() ? "On" : "Off");
        snprintf(buf[M_UPDATE], 96, "Check for updates at start:  %s", sdl3vk_cfg_get("update_check", 1) ? "On" : "Off");
        snprintf(buf[M_FULL], 96, "Fullscreen:  %s", sdl3vk_fullscreen() ? "On" : "Off");
        snprintf(buf[M_SHOT], 96, "Save screenshot  (F12)");
        snprintf(buf[M_QUIT], 96, "Quit game");
        for (int i = 0; i < M_COUNT; i++) lines[i] = buf[i];
        snprintf(buf[M_COUNT], 96, "Esc / B: back     Enter / A: select     Left / Right: change");
        lines[M_COUNT] = buf[M_COUNT];
        sdl3vk_menu_show(lines, M_COUNT + 1, sel);

        int shown = gegpu_present(fbaddr, fmt, stride);
        if (shown < 0) shown = sdl3vk_present_rgba(s_px);
        if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }

        const int ev = sdl3vk_menu_events();
        if (ev && getenv("SR_MENULOG")) fprintf(stderr, "menu: events 0x%x sel %d\n", ev, sel);
        if (ev & (SDL3VK_MENU_TOGGLE | SDL3VK_MENU_BACK)) break;
        if (ev & SDL3VK_MENU_UP)   sel = sel > M_RESUME ? sel - 1 : M_COUNT - 1;
        if (ev & SDL3VK_MENU_DOWN) sel = sel < M_COUNT - 1 ? sel + 1 : M_RESUME;
        const int dir = (ev & SDL3VK_MENU_RIGHT) ? 1 : (ev & SDL3VK_MENU_LEFT) ? -1 : (ev & SDL3VK_MENU_OK) ? 1 : 0;
        if (dir) {
            switch (sel) {
            case M_RESUME: if (ev & SDL3VK_MENU_OK) goto done; break;
            case M_CONTROLS: if (ev & SDL3VK_MENU_OK) controls_run(fbaddr, fmt, stride); break;
            case M_CHEATS: if (ev & SDL3VK_MENU_OK) cheats_run(fbaddr, fmt, stride); break;
            case M_CAMSTYLE: sr_twinstick_set(SR_TS_STYLE, (float)(((int)sr_twinstick_setting(SR_TS_STYLE) + (dir > 0 ? 1 : 2)) % 3)); break;
            case M_FREEAIM: sr_twinstick_set(SR_TS_FREE_AIM, sr_twinstick_setting(SR_TS_FREE_AIM) == 0.0f); break;
            case M_ANALOG: sr_twinstick_set(SR_TS_ANALOG_MOVE, sr_twinstick_setting(SR_TS_ANALOG_MOVE) == 0.0f); break;
            case M_SPEED:
                sr_twinstick_set(SR_TS_SENSITIVITY, sr_twinstick_setting(SR_TS_SENSITIVITY) * (dir > 0 ? 1.15f : 1.0f / 1.15f));
                break;
            case M_INVX: sr_twinstick_set(SR_TS_INVERT_X, sr_twinstick_setting(SR_TS_INVERT_X) == 0.0f); break;
            case M_INVY: sr_twinstick_set(SR_TS_INVERT_Y, sr_twinstick_setting(SR_TS_INVERT_Y) == 0.0f); break;
            case M_RECENTER: sr_twinstick_set(SR_TS_RECENTER, sr_twinstick_setting(SR_TS_RECENTER) == 0.0f); break;
            case M_RES: {
                int v = cfg_scale + dir;
                if (v < 0) v = 6;
                if (v > 6) v = 0;
                apply_render_scale(v);
                break;
            }
            case M_GLOW: sdl3vk_set_glow(!sdl3vk_glow()); break;
            case M_UPSCALE: {   /* Off, 2x, 3x, 4x */
                extern void gegpu_set_upscale(int f);
                int up = sdl3vk_cfg_get("tex_upscale", 1);
                if (up < 2 || up > 4) up = 1;
                up = dir > 0 ? (up >= 4 ? 1 : up + 1) : (up <= 1 ? 4 : up - 1);
                sdl3vk_cfg_set("tex_upscale", up); gegpu_set_upscale(up);
                break;
            }
            case M_PROMPTS: {
                extern void gegpu_set_prompts(int v);
                const int v = !sdl3vk_cfg_get("button_prompts", 0);
                sdl3vk_cfg_set("button_prompts", v); gegpu_set_prompts(v);
                break;
            }
            case M_TEXFILT: case M_UIFILT: {
                extern void gegpu_set_filter(int ui, int v);
                const char *k = sel == M_UIFILT ? "ui_filter" : "tex_filter";
                const int v = (sdl3vk_cfg_get(k, 0) + (dir > 0 ? 1 : 2)) % 3;
                sdl3vk_cfg_set(k, v); gegpu_set_filter(sel == M_UIFILT, v);
                break;
            }
            case M_SHOWFPS: sdl3vk_set_show_fps(!sdl3vk_show_fps()); break;
            case M_UPDATE: sdl3vk_cfg_set("update_check", !sdl3vk_cfg_get("update_check", 1)); break;
            case M_WIDE: sdl3vk_set_widescreen(!sdl3vk_cfg_get("widescreen", 0)); break;
            case M_INTRO: sdl3vk_cfg_set("skip_intro", !sdl3vk_cfg_get("skip_intro", 0)); break;
            case M_FPS: {
                const int on = !gegpu_interp_enabled();
                gegpu_interp_set(on);
                sdl3vk_cfg_set("frame_interpolation", on);
                break;
            }
            case M_FULL: sdl3vk_set_fullscreen(!sdl3vk_fullscreen()); break;
            case M_SHOT: if (ev & SDL3VK_MENU_OK) sdl3vk_request_screenshot(); break;
            case M_QUIT: if (ev & SDL3VK_MENU_OK) { sdl3vk_shutdown(); _Exit(0); } break;
            default: break;
            }
        }
        Sleep(15);
    }
done:
    sdl3vk_menu_show(NULL, 0, 0);
    s_input_block = 1;
}

#ifdef __ANDROID__
/* Android: the settings menu is a native panel (SettingsPanel.java) over the paused game. It
 * gets every setting as JSON; its changes come back through a queue (settings_android.c) and are
 * applied here, on the game thread. Keys match the JSON's "v" object; "bind:<i>" / "cheat:<i>"
 * set one controller binding / cheat; "close", "quit", "shot", "bind_reset", "cheats_off". */
extern int sa_show(const char *json);
extern int sa_poll(char *key, int cap, float *val);
extern const char *sdl3vk_bind_id(int a);
extern int  sdl3vk_bind_pad(int a);
extern void sdl3vk_bind_set_pad(int a, int pad);
extern float sdl3vk_input_get(const char *k);
extern void sdl3vk_input_set(const char *k, float v);
extern int sr_cheat_count(void); extern int sr_cheat_available(int i);
extern int sr_cheat_on(int i); extern const char *sr_cheat_id(int i);
extern void sr_cheat_toggle(int i); extern void sr_cheats_all_off(void);
extern const char *sr_version(void); extern const char *sr_update_available(void);
extern void gegpu_set_upscale(int f); extern void gegpu_set_prompts(int v);
extern void gegpu_set_filter(int ui, int v);

static int settings_json(char *o, int cap) {
    int n = 0;
#define J(...) do { if (n < cap) n += snprintf(o + n, (size_t)(cap - n), __VA_ARGS__); } while (0)
    const int boot_res = sdl3vk_render_scale_cfg();   /* applied live: nothing waits for a restart */
    const char *up = sr_update_available();
    J("{\"ver\":\"%s\",\"upd\":\"%s\",\"scale_now\":%d,\"boot_res\":%d,\"v\":{",
      sr_version(), up ? up : "", sdl3vk_render_scale(), boot_res);
    {   int f = 30;
        if (gegpu_interp_enabled()) { f = sdl3vk_refresh_cfg(); if (f <= 0) f = (int)(sdl3vk_display_hz() + 0.5f); if (f < 60) f = 60; }
        J("\"fps\":%d,", f); }
    { extern int g_ge_hud_edges; J("\"hudedges\":%d,", g_ge_hud_edges != 0); }
    {   extern int sdl3vk_fps_shown(void); extern int sdl3vk_gpu_modest(void);
        const int capfps = s_hfr && s_hfr_cap < 99 ? s_hfr_cap * 30 : 0;
        J("\"perf_fps\":%d,\"perf_cap\":%d,\"gpu_modest\":%d,", sdl3vk_fps_shown(), capfps, sdl3vk_gpu_modest()); }
    J("\"res\":%d,\"wide\":%d,\"fps60\":%d,\"glow\":%d,\"texfilt\":%d,\"uifilt\":%d,",
      sdl3vk_render_scale_cfg(), sdl3vk_cfg_get("widescreen", 0) != 0, gegpu_interp_enabled() != 0,
      sdl3vk_glow() != 0, sdl3vk_cfg_get("tex_filter", 0) % 3, sdl3vk_cfg_get("ui_filter", 0) % 3);
    {   int u = sdl3vk_cfg_get("tex_upscale", 1); if (u < 2 || u > 4) u = 1;
        J("\"upscale\":%d,\"showfps\":%d,", u, sdl3vk_show_fps() != 0); }
    J("\"camstyle\":%d,\"freeaim\":%d,\"analog\":%d,\"camspeed\":%.3f,\"invx\":%d,\"invy\":%d,\"recenter\":%d,",
      (int)sr_twinstick_setting(SR_TS_STYLE) % 3, sr_twinstick_setting(SR_TS_FREE_AIM) != 0.0f,
      sr_twinstick_setting(SR_TS_ANALOG_MOVE) != 0.0f, sr_twinstick_setting(SR_TS_SENSITIVITY),
      sr_twinstick_setting(SR_TS_INVERT_X) != 0.0f, sr_twinstick_setting(SR_TS_INVERT_Y) != 0.0f,
      sr_twinstick_setting(SR_TS_RECENTER) != 0.0f);
    J("\"skipintro\":%d,\"prompts\":%d,\"update\":%d,\"bumpers\":%d,\"deadzone_l\":%.2f,\"deadzone_r\":%.2f},",
      sdl3vk_cfg_get("skip_intro", 0) != 0, sdl3vk_cfg_get("button_prompts", 0) != 0,
      sdl3vk_cfg_get("update_check", 1) != 0, sdl3vk_input_get("bumpers") != 0.0f,
      sdl3vk_input_get("deadzone_l"), sdl3vk_input_get("deadzone_r"));
    J("\"binds\":[");
    for (int a = 0; a < sdl3vk_bind_count(); a++)
        J("%s{\"i\":%d,\"id\":\"%s\",\"pad\":%d}", a ? "," : "", a, sdl3vk_bind_id(a), sdl3vk_bind_pad(a));
    J("],\"cheats\":[");
    for (int i = 0; i < sr_cheat_count(); i++)
        J("%s{\"i\":%d,\"id\":\"%s\",\"on\":%d,\"ok\":%d}", i ? "," : "", i, sr_cheat_id(i),
          sr_cheat_on(i), sr_cheat_available(i));
    J("]}");
#undef J
    return n < cap;
}

static void settings_apply(const char *k, float v, int *close) {
    const int iv = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
    if (getenv("SR_MENULOG")) fprintf(stderr, "settings: %s = %g\n", k, v);
    if      (!strcmp(k, "close")) *close = 1;
    else if (!strcmp(k, "quit")) { sdl3vk_shutdown(); _Exit(0); }
    else if (!strcmp(k, "shot")) sdl3vk_request_screenshot();
    else if (!strcmp(k, "res")) apply_render_scale(iv < 0 ? 0 : iv > 6 ? 6 : iv);
    else if (!strcmp(k, "wide")) sdl3vk_set_widescreen(iv != 0);
    else if (!strcmp(k, "hudedges")) { extern int g_ge_hud_edges; g_ge_hud_edges = iv != 0; sdl3vk_cfg_set("hud_edges", iv != 0); }
    else if (!strcmp(k, "fps60")) { gegpu_interp_set(iv != 0); sdl3vk_cfg_set("frame_interpolation", iv != 0); }
    else if (!strcmp(k, "fps")) {           /* 30: the game's own; 60+: in-between frames at that rate */
        gegpu_interp_set(iv > 30); sdl3vk_cfg_set("frame_interpolation", iv > 30);
        if (iv > 30) sdl3vk_set_refresh_cfg(iv);
        display_refresh_apply();
    }
    else if (!strcmp(k, "glow")) sdl3vk_set_glow(iv != 0);
    else if (!strcmp(k, "texfilt") || !strcmp(k, "uifilt")) {
        const int ui = k[0] == 'u', f = ((iv % 3) + 3) % 3;
        sdl3vk_cfg_set(ui ? "ui_filter" : "tex_filter", f); gegpu_set_filter(ui, f);
    }
    else if (!strcmp(k, "upscale")) { const int u = iv >= 2 && iv <= 4 ? iv : 1; sdl3vk_cfg_set("tex_upscale", u); gegpu_set_upscale(u); }
    else if (!strcmp(k, "showfps")) sdl3vk_set_show_fps(iv != 0);
    else if (!strcmp(k, "camstyle")) sr_twinstick_set(SR_TS_STYLE, (float)(((iv % 3) + 3) % 3));
    else if (!strcmp(k, "freeaim")) sr_twinstick_set(SR_TS_FREE_AIM, iv != 0);
    else if (!strcmp(k, "analog")) sr_twinstick_set(SR_TS_ANALOG_MOVE, iv != 0);
    else if (!strcmp(k, "camspeed")) sr_twinstick_set(SR_TS_SENSITIVITY, v < 0.1f ? 0.1f : v > 5.0f ? 5.0f : v);
    else if (!strcmp(k, "invx")) sr_twinstick_set(SR_TS_INVERT_X, iv != 0);
    else if (!strcmp(k, "invy")) sr_twinstick_set(SR_TS_INVERT_Y, iv != 0);
    else if (!strcmp(k, "recenter")) sr_twinstick_set(SR_TS_RECENTER, iv != 0);
    else if (!strcmp(k, "skipintro")) sdl3vk_cfg_set("skip_intro", iv != 0);
    else if (!strcmp(k, "prompts")) { sdl3vk_cfg_set("button_prompts", iv != 0); gegpu_set_prompts(iv != 0); }
    else if (!strcmp(k, "update")) sdl3vk_cfg_set("update_check", iv != 0);
    else if (!strcmp(k, "textsize")) {
        int pct = (int)(v * 100.0f + 0.5f);
        if (pct < 50) pct = 50; else if (pct > 300) pct = 300;
        sdl3vk_cfg_set("text_scale", pct);
    }
    else if (!strcmp(k, "bumpers") || !strcmp(k, "deadzone_l") || !strcmp(k, "deadzone_r")) sdl3vk_input_set(k, v);
    else if (!strcmp(k, "bind_reset")) sdl3vk_bind_reset();
    else if (!strcmp(k, "cheats_off")) sr_cheats_all_off();
    else if (!strncmp(k, "bind:", 5)) sdl3vk_bind_set_pad(atoi(k + 5), iv);
    else if (!strncmp(k, "cheat:", 6)) {
        const int i = atoi(k + 6);
        if ((sr_cheat_on(i) != 0) != (iv != 0)) sr_cheat_toggle(i);
    }
    else fprintf(stderr, "settings: unknown key %s\n", k);
}

/* Returns 0 when the panel could not be opened (the caller shows the built-in menu). */
static int menu_run_android(uint32_t fbaddr, int fmt, uint32_t stride) {
    static char json[16384];
    if (!settings_json(json, sizeof(json))) { fprintf(stderr, "settings: JSON too long\n"); return 0; }
    fprintf(stderr, "settings: opening the panel (%d bytes)\n", (int)strlen(json));
    if (!sa_show(json)) return 0;
    int close = 0, frames = 0;
    uint64_t last = 0;
    while (!close) {
        /* the paused frame under the panel does not change: present it a few times, then only
         * twice a second (re-presenting at 60 fps kept the GPU near 100% behind a still image) */
        LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
        const uint64_t now_ms = (uint64_t)(c.QuadPart / (f.QuadPart / 1000));
        if (frames < 3 || now_ms - last >= 500) {
            int shown = gegpu_present(fbaddr, fmt, stride);
            if (shown < 0) shown = sdl3vk_present_rgba(s_px);
            if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
            frames++; last = now_ms;
        } else Sleep(16);
        (void)sdl3vk_menu_events();                       /* the panel handles Back / its buttons */
        char k[48]; float v;
        while (!close && sa_poll(k, sizeof(k), &v)) settings_apply(k, v, &close);
    }
    (void)sdl3vk_menu_events();
    s_input_block = 1;
    return 1;
}
#endif
#endif

#ifdef SR_SDL3VK
/* Modal list dialog over the last game frame (the PSP system save/load screens). Items are
 * single lines; details[i] (may hold '
') is shown under the list for the selected item.
 * Returns 1 = chosen (*sel), 0 = backed out, -1 = no window (headless: caller decides). */
int gui_dialog(const char *title, const char *const *items, int n, const char *const *details,
               int *sel, const char *help) {
    if (!s_on || !s_sdl3 || !s_last_ok || n <= 0) return -1;
    enum { VIS = 7 };
    int cur = *sel < 0 || *sel >= n ? 0 : *sel, top = 0;
    (void)sdl3vk_menu_events();                    /* drop presses made before the dialog */
    { extern uint32_t ctrlsrv_take_presses(void); (void)ctrlsrv_take_presses(); }
    int result = 0;
    for (;;) {
        if (cur < top) top = cur;
        if (cur >= top + VIS) top = cur - VIS + 1;
        char buf[16][96]; const char *lines[16]; int k = 0, selline = 1;
        snprintf(buf[k], 96, "%s", title); k++;
        for (int i = top; i < n && i < top + VIS; i++) {
            if (i == cur) selline = k;
            snprintf(buf[k], 96, "%s%s", items[i], (i == top + VIS - 1 && i < n - 1) ? "   ..." : ""); k++;
        }
        snprintf(buf[k], 96, " "); k++;
        if (details && details[cur]) {
            const char *d = details[cur];
            while (*d && k < 15) {
                const char *e = strchr(d, '\n'); int len = e ? (int)(e - d) : (int)strlen(d);
                if (len > 90) len = 90;
                snprintf(buf[k], 96, "   %.*s", len, d); k++;
                if (!e) break;
                d = e + 1;
            }
        }
        if (k < 16) { snprintf(buf[k], 96, "%s", help ? help : "X / Enter: select     Z / Backspace: back"); k++; }
        for (int i = 0; i < k; i++) lines[i] = buf[i];
        sdl3vk_menu_show(lines, k, selline);
        int shown = gegpu_present(s_last_fb, s_last_fmt, s_last_stride);
        if (shown < 0) shown = sdl3vk_present_rgba(s_px);
        if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
        int ev = sdl3vk_menu_events();
        {   /* the test control channel (ctrl_server.c) presses PSP buttons */
            extern uint32_t ctrlsrv_take_presses(void);
            const uint32_t b = ctrlsrv_take_presses();
            if (b & 0x0010u) ev |= SDL3VK_MENU_UP;
            if (b & 0x0040u) ev |= SDL3VK_MENU_DOWN;
            if (b & 0x4000u) ev |= SDL3VK_MENU_OK;
            if (b & 0x2000u) ev |= SDL3VK_MENU_BACK;
        }
        if (ev & SDL3VK_MENU_UP)   cur = cur > 0 ? cur - 1 : n - 1;
        if (ev & SDL3VK_MENU_DOWN) cur = cur < n - 1 ? cur + 1 : 0;
        if (ev & SDL3VK_MENU_OK)   { result = 1; break; }
        if (ev & (SDL3VK_MENU_BACK | SDL3VK_MENU_TOGGLE)) { result = 0; break; }
        Sleep(15);
    }
    sdl3vk_menu_show(NULL, 0, 0);
    s_input_block = 1;                             /* the confirming press must not reach the game */
    *sel = cur;
    return result;
}
#else
int gui_dialog(const char *title, const char *const *items, int n, const char *const *details,
               int *sel, const char *help) { (void)title; (void)items; (void)n; (void)details; (void)sel; (void)help; return -1; }
#endif

/* Opening the menu, changing the resolution or the display rate stalls the game thread for a
 * moment: the vblanks that arrive late then say nothing about the device's speed. The frame-rate
 * adaptation ignores them for a few seconds (adapt_hold), and a new resolution / fps setting
 * starts again from the full rate (adapt_reset). */
static double s_adapt_grace = 0.0;
static double adapt_now(void) {
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)s_freq.QuadPart;
}
static void adapt_hold(double secs) {
    const double t = adapt_now() + secs;
    if (t > s_adapt_grace) s_adapt_grace = t;
}
static int s_hfr_backoff = 0;           /* failed raises in a row (hfr_adapt) */
static void adapt_reset(void) { s_hfr_cap = 99; s_hfr_backoff = 0; adapt_hold(4.0); }


#ifdef SR_SDL3VK
static void latch_input(void) {
    s_buttons = sdl3vk_buttons();
    sdl3vk_analog(&s_lx, &s_ly);
    sdl3vk_rstick(&s_rx, &s_ry);
    s_pad_present = sdl3vk_pad_present();
    if (s_input_block) {          /* after the menu: ignore input until everything is released */
        if (s_buttons == 0 && s_lx > 88 && s_lx < 168 && s_ly > 88 && s_ly < 168) s_input_block = 0;
        else { s_buttons = 0; s_lx = s_ly = 128; s_rx = s_ry = 0.0f; }
    }
}

static void maybe_open_menu(uint32_t fbaddr, int fmt, uint32_t stride) {
    if (!(sdl3vk_menu_events() & SDL3VK_MENU_TOGGLE)) return;
    s_fi_phase = 0;
    sdl3vk_pq_wait(-1);                         /* the menu presents on its own */
#ifdef __ANDROID__
    if (!menu_run_android(fbaddr, fmt, stride))
#endif
    menu_run(fbaddr, fmt, stride);
    adapt_hold(3.0);                            /* the menu's pause made vblanks late */
}

static void maybe_encrypted_notice(void) {
    /* an encrypted save was met (savedata.c): explain once there is a frame to draw on */
    extern int g_sd_encrypted_notice; extern void sr_savedata_encrypted_notice(void);
    if (g_sd_encrypted_notice == 1 && s_last_ok) {
        g_sd_encrypted_notice = 2;
        s_fi_phase = 0;
        sdl3vk_pq_wait(-1);
        sr_savedata_encrypted_notice();
    }
}

/* A PC that can't keep up with 60 fps here (vblanks keep arriving late) would slow the whole
 * game down, sound included: show the game's own 30 fps for a while, then try again (waiting
 * longer each time it fails, up to a minute). Returns 1 while in-between frames are dropped. */
static int fi_adapt_drop(void) {
    static int drop = 0; static double retry_at = 0.0, hold = 4.0, calm_since = 0.0;
    {
        extern float sched_late_fraction(void);
        LARGE_INTEGER c; QueryPerformanceCounter(&c);
        const double now_s = (double)c.QuadPart / (double)s_freq.QuadPart;
        static int adapt = -1;                     /* SR_INTERP_ADAPT=0: never drop (tests) */
        if (adapt < 0) { const char *e = getenv("SR_INTERP_ADAPT"); adapt = !(e && e[0] == '0'); }
        const float late = adapt && now_s >= s_adapt_grace ? sched_late_fraction() : 0.0f;
        if (!drop && late > 0.3f) {
            drop = 1; retry_at = now_s + hold;
            fprintf(stderr, "interp: falling behind (%.0f%% of vblanks late), 30 fps for %.0f s\n", late * 100.0f, hold);
            if (hold < 60.0) hold *= 2.0;
        } else if (drop && now_s >= retry_at && late < 0.05f) {
            drop = 0;
            fprintf(stderr, "interp: trying in-between frames again\n");
        }
        if (drop || late >= 0.02f) calm_since = 0.0;   /* 60 fps holding a minute: forget old failures */
        else if (calm_since == 0.0) calm_since = now_s;
        else if (now_s - calm_since > 60.0) hold = 4.0;
    }
    return drop;
}
#endif

#ifdef SR_SDL3VK
/* High refresh rate on a device that can't keep up (vblanks arrive late, the game and its sound
 * slow down): one in-between frame fewer per game frame at a time (144 -> 120 -> 90 -> 60 -> 30
 * fps at the game's 30), and one more again after 15 s without trouble. */
static int hfr_adapt(int k, uint64_t nvb) {
    extern float sched_late_fraction(void);
    static int adapt = -1;
    int cap = s_hfr_cap;
    static double cool_until = 0.0, calm_since = 0.0, raised_at = -1e9;
    if (adapt < 0) { const char *e = getenv("SR_INTERP_ADAPT"); adapt = !(e && e[0] == '0'); }
    if (!adapt) return k;
    const double now_s = adapt_now();
    if (now_s < s_adapt_grace) { calm_since = 0.0; return k < cap ? k : cap; }
    const float late = sched_late_fraction();
    if (late > 0.25f && now_s >= cool_until && (cap > k ? k : cap) > 1) {
        cap = (cap > k ? k : cap) - 1;
        cool_until = now_s + 2.0;                  /* the late average needs ~1 s to settle */
        if (now_s - raised_at < 20.0 && s_hfr_backoff < 3) s_hfr_backoff++;   /* that raise failed */
        fprintf(stderr, "hfr: falling behind (%.0f%% of vblanks late), %d frames per game frame (%.0f fps)\n",
                late * 100.0f, cap, cap * 59.94 / (double)nvb);
    }
    /* "calm": a few late vblanks (scene loading) are normal at any rate; only a steady share
     * (the drop above) means the device can't keep up. Each failed raise doubles the wait. */
    const double calm_need = 10.0 * (double)(1 << s_hfr_backoff);
    if (late >= 0.08f) calm_since = 0.0;
    else if (calm_since == 0.0) calm_since = now_s;
    else if (now_s - calm_since > calm_need && cap < k) {
        cap++; calm_since = now_s; cool_until = now_s + 2.0; raised_at = now_s;
        fprintf(stderr, "hfr: trying %d frames per game frame\n", cap);
    }
    if (now_s - raised_at > 60.0 && s_hfr_backoff > 0 && cap >= k) s_hfr_backoff = 0;   /* full rate holds */
    s_hfr_cap = cap;
    return k < cap ? k : cap;
}

#endif

void gui_present(uint32_t fbaddr, int fmt, uint32_t stride) {
    if (!s_on) return;
    if (stride == 0) stride = 512;
    s_last_fb = fbaddr; s_last_fmt = fmt; s_last_stride = stride; s_last_ok = 1;
    { extern volatile int g_drawlog_on; if (g_drawlog_on) g_drawlog_on--; }   /* 2: start at this frame, 1: log, 0: done */

#ifdef SR_SDL3VK
    { extern float g_ge_ws; if (s_sdl3) g_ge_ws = sdl3vk_widescreen_factor(); }   /* next frame's squeeze */
    { extern void ge_ws_frame(void); ge_ws_frame(); }                 /* HUD anchoring starts over */
    { extern int g_ge_hud_edges; static int once = 0; if (s_sdl3 && !once) { once = 1; g_ge_hud_edges = sdl3vk_cfg_get("hud_edges", 0) != 0;   /* off: pieces of one text box / menu could tear apart */ } }
    if (s_sdl3) sdl3vk_fps_game_frame();
    { extern uint32_t g_ge_skip_glow, g_ge_glow_buf; g_ge_skip_glow = (s_sdl3 && !sdl3vk_glow()) ? ADDR_GLOW_BUFFER : 0;
      g_ge_glow_buf = ADDR_GLOW_BUFFER; }
    if (s_sdl3) {
        /* GPU-resident framebuffer: blit straight from the GE's target image. Falls back
         * to the guest-VRAM convert for CPU-written frames (movies) or pure software GE.
         * With frame interpolation, a game frame finished every second vblank (the game's
         * 30 fps) is not shown now: the next vblank shows a frame halfway between it and the
         * previous one, the vblank after that shows the frame itself (gui_vblank). */
        int shown = 1;
        void *mid = NULL;
        extern int sched_fast_forward(void);
        if (sched_fast_forward()) {           /* intro skip: show every 4th frame, no waiting */
            static unsigned ffn = 0;
            s_fi_phase = 0;
            if ((ffn++ & 3) != 0) return;
            sdl3vk_pq_wait(-1);
            shown = gegpu_present(fbaddr, fmt, stride);
            if (shown < 0) { convert_fb(fbaddr, fmt, stride); shown = sdl3vk_present_rgba(s_px); }
            if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
            maybe_open_menu(fbaddr, fmt, stride);
            latch_input();
            return;
        }
        { static int once = 0; if (!once) { once = 1; display_refresh_apply(); } }
#ifdef __ANDROID__
        {   /* SR_CTRL "set <key> <value>": a settings change from the test channel */
            extern char g_ctrl_set_k[32]; extern float g_ctrl_set_v; extern int g_ctrl_set_pending;
            if (__atomic_load_n(&g_ctrl_set_pending, __ATOMIC_ACQUIRE)) {
                int close = 0; settings_apply(g_ctrl_set_k, g_ctrl_set_v, &close);
                __atomic_store_n(&g_ctrl_set_pending, 0, __ATOMIC_RELEASE);
            }
        }
#endif
        extern int g_mpeg_live;
        const int mpeg_live = g_mpeg_live > 0;
        { extern int g_ge_interp_on; g_ge_interp_on = gegpu_interp_enabled() && !mpeg_live; }
        s_hfr = gegpu_interp_enabled() && sdl3vk_target_hz() > 65.0f;
        if (s_hfr) {
            /* High refresh rate: this game frame's in-between frames and the frame itself are
             * rendered now and handed to the presenter thread, spread evenly over the game frame
             * starting at the next vblank (one game frame behind, as the 60 fps mode). */
            extern uint64_t sched_vblank_count(void);
            extern uint64_t sched_us_to_vblank(void);
            static uint64_t last_flip = 0;
            static int set = 0;
            const uint64_t vb = sched_vblank_count();
            uint64_t nvb = vb - last_flip;
            if (nvb < 1 || nvb > 4) nvb = 2;              /* first frame, after a pause */
            last_flip = vb;
            s_fi_phase = 0;
            const double period_s = (double)nvb / 59.94;
            int k = mpeg_live ? 1 : hfr_adapt((int)(period_s * sdl3vk_target_hz() + 0.5), nvb);
            if (k < 1) k = 1;
            if (k > GEGPU_HFR_MAX) k = GEGPU_HFR_MAX;
            set ^= 1;
            sdl3vk_pq_wait(set);                          /* the presenter is done with this set */
            void *out[GEGPU_HFR_MAX];
            const int n = gegpu_interp_frames(fbaddr, fmt, k, set, out);
            { extern void ge_interp_frame(void); ge_interp_frame(); }   /* skinned-draw tables */
            if (n > 0) {
                const int sc = sdl3vk_render_scale();
                const unsigned long long base = sdl3vk_now_ns() + sched_us_to_vblank() * 1000ull;
                const double step = period_s * 1e9 / (double)k;
                for (int i = 0; i < n; i++) {
                    const int j = i < n - 1 ? i : k - 1;      /* the real frame keeps its slot */
                    sdl3vk_pq_push(out[i], 480 * sc, 272 * sc, set, base + (unsigned long long)(j * step));
                }
            } else {                                      /* movie / CPU frame: shown directly */
                sdl3vk_pq_wait(-1);
                shown = gegpu_present(fbaddr, fmt, stride);
                if (shown < 0) { convert_fb(fbaddr, fmt, stride); shown = sdl3vk_present_rgba(s_px); }
            }
            {   /* SR_HFRLOG=1: every 5 s, frames shown / dropped by the presenter */
                static int on = -1; static unsigned frames = 0;
                if (on < 0) on = getenv("SR_HFRLOG") ? 1 : 0;
                if (on && ++frames >= 150) {
                    unsigned sh, dr; sdl3vk_pq_stats(&sh, &dr);
                    fprintf(stderr, "HFR: target %.0f Hz, k %d, last n %d, presented %u, dropped late %u (in %u game frames)\n",
                            sdl3vk_target_hz(), k, n, sh, dr, frames);
                    frames = 0;
                }
            }
        } else if (gegpu_interp_enabled()) {
            extern uint64_t sched_vblank_count(void);
            static uint64_t last_flip = 0;
            const uint64_t vb = sched_vblank_count();
            if (s_fi_phase) fi_show_held();              /* still holding the previous frame */
            const int drop = mpeg_live ? 1 : fi_adapt_drop();
            mid = gegpu_interp_frame(fbaddr, fmt, !drop && vb - last_flip == 2 ? 0.5f : -1.0f);
            { extern void ge_interp_frame(void); ge_interp_frame(); }   /* skinned-draw tables */
            last_flip = vb;
        }
        if (mid) {
            s_fi_img = mid; s_fi_fb = fbaddr; s_fi_fmt = fmt; s_fi_stride = stride; s_fi_phase = 1;
        } else {
            shown = gegpu_present(fbaddr, fmt, stride);
            if (shown < 0) {
                convert_fb(fbaddr, fmt, stride);
                shown = sdl3vk_present_rgba(s_px);
            }
        }
        if (shown == 0) { sdl3vk_shutdown(); _Exit(0); }
        /* SR_PACELOG=1: every 5 s, how evenly frames were presented (stutter hunting) */
        {
            static int on = -1;
            if (on < 0) on = getenv("SR_PACELOG") ? 1 : 0;
            if (on) {
                static LARGE_INTEGER prev, t0;
                static unsigned n, slow, vslow; static double maxgap;
                LARGE_INTEGER now; QueryPerformanceCounter(&now);
                if (prev.QuadPart) {
                    double g = (double)(now.QuadPart - prev.QuadPart) * 1000.0 / (double)s_freq.QuadPart;
                    n++; if (g > 40.0) slow++; if (g > 70.0) vslow++; if (g > maxgap) maxgap = g;
                } else t0 = now;
                prev = now;
                if ((double)(now.QuadPart - t0.QuadPart) / (double)s_freq.QuadPart >= 5.0) {
                    extern uint64_t sched_vblank_count(void); extern float sched_late_fraction(void);
                    static uint64_t vb0 = 0; const uint64_t vbn = sched_vblank_count();
                    fprintf(stderr, "PACE 5s: presents %u, gaps >40ms %u, >70ms %u, max %.0f ms, vblanks %llu (300 = full speed), late %.0f%%\n",
                            n, slow, vslow, maxgap, (unsigned long long)(vbn - vb0), sched_late_fraction() * 100.0f);
                    vb0 = vbn;
                    n = slow = vslow = 0; maxgap = 0; t0 = now;
                }
            }
        }
        maybe_encrypted_notice();
        maybe_open_menu(fbaddr, fmt, stride);
        latch_input();
        goto pace;
    }
#endif

#ifdef _WIN32
    MSG msg;
    while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { _Exit(0); }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    uint8_t lx = 128, ly = 128;
    s_buttons = read_keys() | read_pad(&lx, &ly);
    s_lx = lx; s_ly = ly;

    convert_fb(fbaddr, fmt, stride);
    HDC dc = GetDC(s_hwnd);
    RECT cr; GetClientRect(s_hwnd, &cr);
    StretchDIBits(dc, 0, 0, cr.right, cr.bottom, 0, 0, PSP_W, PSP_H,
                  s_px, &s_bmi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(s_hwnd, dc);
#endif

#ifdef SR_SDL3VK
pace:
#endif
    /* Pace to ~60 Hz so the intro/menus play at a watchable speed. Skipped when the scheduler
     * already paces vblanks to real time (the default): pacing twice on unaligned grids makes
     * frames miss their vblank and costs a whole extra period (30/20 fps quantization). */
    {
        extern int sched_vbl_paced(void);
        if (sched_vbl_paced()) { QueryPerformanceCounter(&s_last); return; }
    }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double dt = (double)(now.QuadPart - s_last.QuadPart) / (double)s_freq.QuadPart;
    double target = 1.0 / 60.0;
    if (dt < target) {
        DWORD ms = (DWORD)((target - dt) * 1000.0);
        if (ms > 0 && ms < 100) Sleep(ms);
    }
    QueryPerformanceCounter(&s_last);
}
