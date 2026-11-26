// eboot_decrypt: the decrypted game program from the player's own disc image.
//
//   eboot_decrypt <game.iso> <out.elf>
//
// Reads PSP_GAME/SYSDIR/EBOOT.BIN from the ISO9660 image, decrypts the ~PSP module with
// PPSSPP's PRX decrypter (PrxDecrypter.cpp, GPL-2.0-or-later) and libkirk (GPL-3.0-or-later),
// and writes the ELF. This program as a whole is therefore GPL-3.0-or-later.
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#ifndef _WIN32
#include <strings.h>
#endif
#include "Core/ELF/PrxDecrypter.h"
#include "eboot_decrypt.h"

static void set_err(char *err, int errcap, const char *fmt, ...) {
    if (!err || errcap <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, (size_t)errcap, fmt, ap);
    va_end(ap);
    err[errcap - 1] = '\0';
}

static bool read_at(FILE *f, uint64_t off, void *buf, size_t n) {
#ifdef _WIN32
    return _fseeki64(f, (long long)off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
#else
    return fseeko(f, (off_t)off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
#endif
}

static int ascii_icmp(const char *a, const char *b) {
#ifdef _WIN32
    return _stricmp(a, b);
#else
    return strcasecmp(a, b);
#endif
}

// Find a file by path in an ISO9660 image. Returns false if absent or not an ISO9660 image.
static bool iso_find(FILE *f, const char *path, uint32_t *lba, uint32_t *size, bool *is_iso) {
    *is_iso = false;
    uint8_t pvd[2048];
    if (!read_at(f, 16ULL * 2048, pvd, sizeof(pvd)) || memcmp(pvd + 1, "CD001", 5) != 0) return false;
    *is_iso = true;
    uint32_t dlba = pvd[156 + 2] | (pvd[156 + 3] << 8) | (pvd[156 + 4] << 16) | ((uint32_t)pvd[156 + 5] << 24);
    uint32_t dsize = pvd[156 + 10] | (pvd[156 + 11] << 8) | (pvd[156 + 12] << 16) | ((uint32_t)pvd[156 + 13] << 24);
    std::string rest = path;
    while (!rest.empty()) {
        if (dsize == 0 || dsize > 16u * 1024 * 1024) return false;
        size_t sl = rest.find('/');
        std::string name = rest.substr(0, sl);
        rest = sl == std::string::npos ? "" : rest.substr(sl + 1);
        std::vector<uint8_t> dir(dsize);
        if (!read_at(f, (uint64_t)dlba * 2048, dir.data(), dsize)) return false;
        bool found = false;
        for (uint32_t o = 0; o < dsize;) {
            uint8_t len = dir[o];
            if (!len) { o = (o / 2048 + 1) * 2048; continue; }
            if (len < 33 || (uint64_t)o + len > dsize) return false;
            uint8_t nl = dir[o + 32];
            if (33u + nl > len) return false;
            std::string n((const char *)&dir[o + 33], nl);
            size_t semi = n.find(';'); if (semi != std::string::npos) n.resize(semi);
            if (ascii_icmp(n.c_str(), name.c_str()) == 0) {
                dlba = dir[o + 2] | (dir[o + 3] << 8) | (dir[o + 4] << 16) | ((uint32_t)dir[o + 5] << 24);
                dsize = dir[o + 10] | (dir[o + 11] << 8) | (dir[o + 12] << 16) | ((uint32_t)dir[o + 13] << 24);
                found = true;
                break;
            }
            o += len;
        }
        if (!found) return false;
    }
    *lba = dlba; *size = dsize;
    return true;
}

// libkirk/ec.c keeps curve parameters in file-scope globals; serialize decryption calls so
// repeated or concurrent invocations never step on each other.
static std::mutex g_decrypt_mu;

extern "C" int t3b_eboot_decrypt(const char *iso_path, const char *out_elf_path, char *err, int errcap) {
    if (err && errcap > 0) err[0] = '\0';
    if (!iso_path || !iso_path[0] || !out_elf_path || !out_elf_path[0]) {
        set_err(err, errcap, "invalid input or output path");
        return 2;
    }

    FILE *f = fopen(iso_path, "rb");
    if (!f) {
        set_err(err, errcap, "cannot open %s: %s", iso_path, strerror(errno));
        return 1;
    }

    try {
        uint32_t lba = 0, size = 0;
        bool is_iso = false;
        if (!iso_find(f, "PSP_GAME/SYSDIR/EBOOT.BIN", &lba, &size, &is_iso)) {
            fclose(f);
            if (!is_iso) {
                set_err(err, errcap, "not a valid ISO9660 disc image: %s", iso_path);
            } else {
                set_err(err, errcap, "no PSP_GAME/SYSDIR/EBOOT.BIN in %s (not a PSP game disc image?)", iso_path);
            }
            return 1;
        }
        if (size < 4 || size > 128u * 1024 * 1024) {
            fclose(f);
            set_err(err, errcap, "invalid EBOOT.BIN size (%u bytes)", size);
            return 1;
        }

        std::vector<uint8_t> in(size), out(size + 0x1000);
        if (!read_at(f, (uint64_t)lba * 2048, in.data(), size)) {
            int e = errno;
            fclose(f);
            set_err(err, errcap, "cannot read EBOOT.BIN from ISO%s%s", e ? ": " : "", e ? strerror(e) : "");
            return 1;
        }
        fclose(f);

        uint32_t outsize = size;
        if (memcmp(in.data(), "~PSP", 4) == 0) {
            std::lock_guard<std::mutex> lock(g_decrypt_mu);
            int n = pspDecryptPRX(in.data(), out.data(), size);
            if (n <= 0 || (size_t)n > out.size()) {
                set_err(err, errcap, "decryption failed (%d)", n);
                return 1;
            }
            outsize = (uint32_t)n;
        } else if (memcmp(in.data(), "\x7f" "ELF", 4) == 0) {
            memcpy(out.data(), in.data(), size);   // already plain
        } else {
            set_err(err, errcap, "EBOOT.BIN is neither ~PSP nor ELF");
            return 1;
        }

        if (outsize < 4 || memcmp(out.data(), "\x7f" "ELF", 4) != 0) {
            set_err(err, errcap, "decrypted data is not an ELF");
            return 1;
        }

        FILE *o = fopen(out_elf_path, "wb");
        if (!o) {
            set_err(err, errcap, "cannot write %s: %s", out_elf_path, strerror(errno));
            return 1;
        }
        if (fwrite(out.data(), 1, outsize, o) != outsize) {
            int e = errno;
            fclose(o);
            remove(out_elf_path);
            set_err(err, errcap, "cannot write %s: %s", out_elf_path, e ? strerror(e) : "short write");
            return 1;
        }
        if (fclose(o) != 0) {
            int e = errno;
            remove(out_elf_path);
            set_err(err, errcap, "cannot write %s: %s", out_elf_path, e ? strerror(e) : "close failed");
            return 1;
        }
        return 0;
    } catch (const std::bad_alloc &) {
        fclose(f);
        set_err(err, errcap, "out of memory while decrypting EBOOT.BIN");
        return 1;
    }
}

#ifndef T3B_EBOOT_NO_MAIN
int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: eboot_decrypt <game.iso> <out.elf>\n"); return 2; }
    char err[512];
    if (t3b_eboot_decrypt(argv[1], argv[2], err, (int)sizeof(err)) != 0) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    printf("decrypted -> %s\n", argv[2]);
    return 0;
}
#endif
