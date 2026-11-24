/* sceUtilityOsk on Android. First stage: the on-screen keyboard confirms the game's initial text
 * unchanged (the game only uses it for optional names). Same contract as osk_win.c: copy at most
 * cap-1 characters plus the terminator into out and return 1 for "confirmed". */
#include <wchar.h>
int sr_osk_input(const wchar_t *desc, const wchar_t *initial, wchar_t *out, int cap) {
    (void)desc;
    if (!out || cap <= 0) return 0;
    int n = 0;
    if (initial) while (initial[n] && n < cap - 1) { out[n] = initial[n]; n++; }
    out[n] = 0;
    return 1;
}
