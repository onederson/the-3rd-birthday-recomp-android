/* sceUtilityOsk on Android: opens a native Java AlertDialog (OskDialog.java) via settings_android.c.
 * Same contract as osk_win.c: copy at most cap-1 characters plus the terminator into out and
 * return 1 for "confirmed" (on cancel or failure, preserve initial text and return 1). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

extern int sa_osk(const char *title_utf8, const char *initial_utf8, char *out_utf8, int cap, int max_chars);

static void utf32_to_utf8(const wchar_t *src, char *dst, int dst_cap) {
    if (!dst || dst_cap <= 0) return;
    int pos = 0;
    if (src) {
        while (*src) {
            uint32_t cp = (uint32_t)*src++;
            if (cp > 0xFFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) cp = '?';
            if (cp < 0x80u) {
                if (pos + 1 >= dst_cap) break;
                dst[pos++] = (char)cp;
            } else if (cp < 0x800u) {
                if (pos + 2 >= dst_cap) break;
                dst[pos++] = (char)(0xC0u | (cp >> 6));
                dst[pos++] = (char)(0x80u | (cp & 0x3Fu));
            } else {
                if (pos + 3 >= dst_cap) break;
                dst[pos++] = (char)(0xE0u | (cp >> 12));
                dst[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                dst[pos++] = (char)(0x80u | (cp & 0x3Fu));
            }
        }
    }
    dst[pos] = '\0';
}

static int utf8_to_utf32(const char *src, wchar_t *dst, int dst_cap) {
    if (!dst || dst_cap <= 0) return 0;
    int n = 0;
    if (src) {
        const unsigned char *p = (const unsigned char *)src;
        while (*p && n < dst_cap - 1) {
            uint32_t cp;
            if (*p < 0x80u) {
                cp = *p++;
            } else if ((*p & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
                cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
                p += 2;
            } else if ((*p & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
                cp = ((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) |
                     (uint32_t)(p[2] & 0x3Fu);
                p += 3;
            } else if ((*p & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u &&
                       (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
                cp = ((uint32_t)(p[0] & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
                     ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
                p += 4;
            } else {
                cp = '?';
                p++;
            }
            dst[n++] = (wchar_t)cp;
        }
    }
    dst[n] = 0;
    return n;
}

static void copy_initial(const wchar_t *initial, wchar_t *out, int cap) {
    int n = 0;
    if (initial) while (initial[n] && n < cap - 1) { out[n] = initial[n]; n++; }
    out[n] = 0;
}

int sr_osk_input(const wchar_t *desc, const wchar_t *initial, wchar_t *out, int cap) {
    if (!out || cap <= 0) return 0;
    if (cap == 1) { out[0] = 0; return 1; }

    char title_utf8[512];
    char initial_utf8[1024];
    char stack_out[1024];
    const int out_bytes = cap * 4;              /* UTF-8 needs up to 4 bytes per character */
    char *out_utf8 = (out_bytes <= (int)sizeof(stack_out)) ? stack_out : (char *)malloc((size_t)out_bytes);
    if (!out_utf8) {
        copy_initial(initial, out, cap);
        return 1;
    }

    utf32_to_utf8(desc, title_utf8, (int)sizeof(title_utf8));
    utf32_to_utf8(initial, initial_utf8, (int)sizeof(initial_utf8));

    fprintf(stderr, "osk: shown\n");
    int ok = sa_osk(title_utf8, initial_utf8, out_utf8, out_bytes, cap - 1);
    if (ok) {
        int n = utf8_to_utf32(out_utf8, out, cap);
        fprintf(stderr, "osk: ok (%d chars)\n", n);
    } else {
        fprintf(stderr, "osk: cancelled\n");
        copy_initial(initial, out, cap);
    }

    if (out_utf8 != stack_out) free(out_utf8);
    return 1;
}
