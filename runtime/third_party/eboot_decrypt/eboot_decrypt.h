#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Decrypt PSP_GAME/SYSDIR/EBOOT.BIN from an ISO9660 disc image into an ELF file.
 * Returns 0 on success; on failure returns a non-zero code and writes a short
 * diagnostic message into err (when err != NULL && errcap > 0).
 */
int t3b_eboot_decrypt(const char *iso_path, const char *out_elf_path, char *err, int errcap);

#ifdef __cplusplus
}
#endif
