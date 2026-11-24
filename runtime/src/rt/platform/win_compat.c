#ifndef _WIN32

#define WIN_COMPAT_IMPL
#include "win_compat.h"

#include <dirent.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

int (*g_win_compat_msgbox)(const char *title, const char *text, unsigned flags) = NULL;

static void normalize_path(const char *src, char *dst, size_t dst_sz) {
    size_t i = 0;
    while (src && src[i] && i + 1 < dst_sz) {
        dst[i] = (src[i] == '\\') ? '/' : src[i];
        i++;
    }
    dst[i] = '\0';
}

FILE *wc_fopen(const char *path, const char *mode) {
    if (!path) return NULL;
    char norm[PATH_MAX];
    normalize_path(path, norm, sizeof(norm));
    return fopen(norm, mode);
}

typedef struct WinFindHandle {
    DIR  *dir;
    char  dir_path[PATH_MAX];
    char  pattern[PATH_MAX];
} WinFindHandle;

static void fill_find_data(const char *dir_path, const char *name, WIN32_FIND_DATAA *fd) {
    memset(fd, 0, sizeof(*fd));
    strncpy(fd->cFileName, name, MAX_PATH - 1);
    fd->cFileName[MAX_PATH - 1] = '\0';

    char full_path[PATH_MAX * 2];
    if (strcmp(dir_path, ".") == 0) {
        snprintf(full_path, sizeof(full_path), "%s", name);
    } else {
        snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, name);
    }

    struct stat st;
    if (stat(full_path, &st) == 0) {
        fd->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        fd->nFileSizeLow = (DWORD)(st.st_size & 0xFFFFFFFF);
        fd->nFileSizeHigh = (DWORD)((st.st_size >> 32) & 0xFFFFFFFF);
        uint64_t ft = ((uint64_t)st.st_mtime + 11644473600ULL) * 10000000ULL;
        fd->ftLastWriteTime.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
        fd->ftLastWriteTime.dwHighDateTime = (DWORD)(ft >> 32);
        fd->ftCreationTime = fd->ftLastWriteTime;
        fd->ftLastAccessTime = fd->ftLastWriteTime;
    } else {
        fd->dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
    }
}

HANDLE FindFirstFileA(LPCSTR lpFileName, LPWIN32_FIND_DATAA lpFindFileData) {
    if (!lpFileName || !lpFindFileData) return INVALID_HANDLE_VALUE;

    char norm[PATH_MAX];
    normalize_path(lpFileName, norm, sizeof(norm));

    char dir_path[PATH_MAX];
    const char *pat = NULL;
    char *slash = strrchr(norm, '/');
    if (slash) {
        if (slash == norm) {
            strcpy(dir_path, "/");
        } else {
            size_t dlen = (size_t)(slash - norm);
            memcpy(dir_path, norm, dlen);
            dir_path[dlen] = '\0';
        }
        pat = slash + 1;
    } else {
        strcpy(dir_path, ".");
        pat = norm;
    }

    DIR *d = opendir(dir_path);
    if (!d) return INVALID_HANDLE_VALUE;

    struct dirent *de;
    int matched = 0;
    while ((de = readdir(d)) != NULL) {
        if (fnmatch(pat, de->d_name, FNM_CASEFOLD) == 0) {
            matched = 1;
            break;
        }
    }

    if (!matched) {
        closedir(d);
        return INVALID_HANDLE_VALUE;
    }

    WinFindHandle *h = (WinFindHandle *)malloc(sizeof(WinFindHandle));
    if (!h) {
        closedir(d);
        return INVALID_HANDLE_VALUE;
    }

    h->dir = d;
    strncpy(h->dir_path, dir_path, sizeof(h->dir_path) - 1);
    h->dir_path[sizeof(h->dir_path) - 1] = '\0';
    strncpy(h->pattern, pat, sizeof(h->pattern) - 1);
    h->pattern[sizeof(h->pattern) - 1] = '\0';

    fill_find_data(h->dir_path, de->d_name, lpFindFileData);
    return (HANDLE)h;
}

BOOL FindNextFileA(HANDLE hFindFile, LPWIN32_FIND_DATAA lpFindFileData) {
    if (!hFindFile || hFindFile == INVALID_HANDLE_VALUE || !lpFindFileData) return FALSE;

    WinFindHandle *h = (WinFindHandle *)hFindFile;
    struct dirent *de;
    while ((de = readdir(h->dir)) != NULL) {
        if (fnmatch(h->pattern, de->d_name, FNM_CASEFOLD) == 0) {
            fill_find_data(h->dir_path, de->d_name, lpFindFileData);
            return TRUE;
        }
    }
    return FALSE;
}

BOOL FindClose(HANDLE hFindFile) {
    if (!hFindFile || hFindFile == INVALID_HANDLE_VALUE) return FALSE;
    WinFindHandle *h = (WinFindHandle *)hFindFile;
    if (h->dir) closedir(h->dir);
    free(h);
    return TRUE;
}

BOOL CreateDirectoryA(LPCSTR lpPathName, void *lpSecurityAttributes) {
    (void)lpSecurityAttributes;
    if (!lpPathName) return FALSE;
    char norm[PATH_MAX];
    normalize_path(lpPathName, norm, sizeof(norm));
    return mkdir(norm, 0775) == 0 ? TRUE : FALSE;
}

int _mkdir(const char *path) {
    if (!path) return -1;
    char norm[PATH_MAX];
    normalize_path(path, norm, sizeof(norm));
    return mkdir(norm, 0775);
}

BOOL RemoveDirectoryA(LPCSTR lpPathName) {
    if (!lpPathName) return FALSE;
    char norm[PATH_MAX];
    normalize_path(lpPathName, norm, sizeof(norm));
    return rmdir(norm) == 0 ? TRUE : FALSE;
}

BOOL DeleteFileA(LPCSTR lpFileName) {
    if (!lpFileName) return FALSE;
    char norm[PATH_MAX];
    normalize_path(lpFileName, norm, sizeof(norm));
    return unlink(norm) == 0 ? TRUE : FALSE;
}

BOOL MoveFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName) {
    return MoveFileExA(lpExistingFileName, lpNewFileName, 0);
}

BOOL MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags) {
    (void)dwFlags;
    if (!lpExistingFileName || !lpNewFileName) return FALSE;
    char old_norm[PATH_MAX], new_norm[PATH_MAX];
    normalize_path(lpExistingFileName, old_norm, sizeof(old_norm));
    normalize_path(lpNewFileName, new_norm, sizeof(new_norm));
    return rename(old_norm, new_norm) == 0 ? TRUE : FALSE;
}

BOOL CopyFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, BOOL bFailIfExists) {
    if (!lpExistingFileName || !lpNewFileName) return FALSE;
    char src_n[PATH_MAX], dst_n[PATH_MAX];
    normalize_path(lpExistingFileName, src_n, sizeof(src_n));
    normalize_path(lpNewFileName, dst_n, sizeof(dst_n));
    if (bFailIfExists && access(dst_n, F_OK) == 0) return FALSE;

    FILE *in = fopen(src_n, "rb");
    if (!in) return FALSE;
    FILE *out = fopen(dst_n, "wb");
    if (!out) {
        fclose(in);
        return FALSE;
    }

    char buf[8192];
    size_t n;
    BOOL ok = TRUE;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = FALSE;
            break;
        }
    }
    fclose(in);
    fclose(out);
    return ok;
}

DWORD GetFileAttributesA(LPCSTR lpFileName) {
    if (!lpFileName) return INVALID_FILE_ATTRIBUTES;
    char norm[PATH_MAX];
    normalize_path(lpFileName, norm, sizeof(norm));
    struct stat st;
    if (stat(norm, &st) != 0) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

BOOL GetFileAttributesExA(LPCSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInformation) {
    if (!lpFileName || !lpFileInformation) return FALSE;
    char norm[PATH_MAX];
    normalize_path(lpFileName, norm, sizeof(norm));
    struct stat st;
    if (stat(norm, &st) != 0) return FALSE;

    if (fInfoLevelId == GetFileExInfoStandard) {
        WIN32_FILE_ATTRIBUTE_DATA *fa = (WIN32_FILE_ATTRIBUTE_DATA *)lpFileInformation;
        memset(fa, 0, sizeof(*fa));
        fa->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        fa->nFileSizeLow = (DWORD)(st.st_size & 0xFFFFFFFF);
        fa->nFileSizeHigh = (DWORD)((st.st_size >> 32) & 0xFFFFFFFF);
        uint64_t ft = ((uint64_t)st.st_mtime + 11644473600ULL) * 10000000ULL;
        fa->ftLastWriteTime.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
        fa->ftLastWriteTime.dwHighDateTime = (DWORD)(ft >> 32);
        fa->ftCreationTime = fa->ftLastWriteTime;
        fa->ftLastAccessTime = fa->ftLastWriteTime;
        return TRUE;
    }
    return FALSE;
}

DWORD GetLastError(void) {
    if (errno == EEXIST) return ERROR_ALREADY_EXISTS;
    if (errno == ENOTEMPTY) return ERROR_DIR_NOT_EMPTY;
    if (errno == ENOENT) return ERROR_FILE_NOT_FOUND;
    return (DWORD)errno;
}

void Sleep(DWORD dwMilliseconds) {
    struct timespec ts;
    ts.tv_sec = dwMilliseconds / 1000;
    ts.tv_nsec = (long)(dwMilliseconds % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER *lpFrequency) {
    if (lpFrequency) lpFrequency->QuadPart = 1000000000LL;
    return TRUE;
}

BOOL QueryPerformanceCounter(LARGE_INTEGER *lpPerformanceCount) {
    if (!lpPerformanceCount) return FALSE;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    lpPerformanceCount->QuadPart = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
    return TRUE;
}

ULONGLONG GetTickCount64(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (ULONGLONG)ts.tv_sec * 1000ULL + (ULONGLONG)(ts.tv_nsec / 1000000L);
}

int timeBeginPeriod(UINT uPeriod) {
    (void)uPeriod;
    return 0;
}

int timeEndPeriod(UINT uPeriod) {
    (void)uPeriod;
    return 0;
}

void GetLocalTime(LPSYSTEMTIME lpSystemTime) {
    if (!lpSystemTime) return;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    lpSystemTime->wYear = (WORD)(tm.tm_year + 1900);
    lpSystemTime->wMonth = (WORD)(tm.tm_mon + 1);
    lpSystemTime->wDayOfWeek = (WORD)tm.tm_wday;
    lpSystemTime->wDay = (WORD)tm.tm_mday;
    lpSystemTime->wHour = (WORD)tm.tm_hour;
    lpSystemTime->wMinute = (WORD)tm.tm_min;
    lpSystemTime->wSecond = (WORD)tm.tm_sec;
    lpSystemTime->wMilliseconds = 0;
}

void GetSystemTimeAsFileTime(LPFILETIME lpSystemTimeAsFileTime) {
    if (!lpSystemTimeAsFileTime) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ft = ((uint64_t)ts.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)(ts.tv_nsec / 100);
    lpSystemTimeAsFileTime->dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
    lpSystemTimeAsFileTime->dwHighDateTime = (DWORD)(ft >> 32);
}

BOOL FileTimeToSystemTime(const FILETIME *lpFileTime, LPSYSTEMTIME lpSystemTime) {
    if (!lpFileTime || !lpSystemTime) return FALSE;
    uint64_t val = ((uint64_t)lpFileTime->dwHighDateTime << 32) | lpFileTime->dwLowDateTime;
    time_t sec = 0;
    if (val >= 116444736000000000ULL) {
        sec = (time_t)((val - 116444736000000000ULL) / 10000000ULL);
    }
    struct tm tm;
    gmtime_r(&sec, &tm);
    lpSystemTime->wYear = (WORD)(tm.tm_year + 1900);
    lpSystemTime->wMonth = (WORD)(tm.tm_mon + 1);
    lpSystemTime->wDayOfWeek = (WORD)tm.tm_wday;
    lpSystemTime->wDay = (WORD)tm.tm_mday;
    lpSystemTime->wHour = (WORD)tm.tm_hour;
    lpSystemTime->wMinute = (WORD)tm.tm_min;
    lpSystemTime->wSecond = (WORD)tm.tm_sec;
    lpSystemTime->wMilliseconds = (WORD)((val / 10000ULL) % 1000ULL);
    return TRUE;
}

BOOL FileTimeToLocalFileTime(const FILETIME *lpFileTime, LPFILETIME lpLocalFileTime) {
    if (!lpFileTime || !lpLocalFileTime) return FALSE;
    *lpLocalFileTime = *lpFileTime;
    return TRUE;
}

LONG CompareFileTime(const FILETIME *lpFileTime1, const FILETIME *lpFileTime2) {
    if (!lpFileTime1 || !lpFileTime2) return 0;
    uint64_t v1 = ((uint64_t)lpFileTime1->dwHighDateTime << 32) | lpFileTime1->dwLowDateTime;
    uint64_t v2 = ((uint64_t)lpFileTime2->dwHighDateTime << 32) | lpFileTime2->dwLowDateTime;
    if (v1 < v2) return -1;
    if (v1 > v2) return 1;
    return 0;
}

typedef struct {
    LPTHREAD_START_ROUTINE fn;
    LPVOID arg;
} WinThreadStart;

static void *win_thread_stub(void *p) {
    WinThreadStart s = *(WinThreadStart *)p;
    free(p);
    DWORD ret = s.fn(s.arg);
    return (void *)(intptr_t)ret;
}

HANDLE CreateThread(void *lpThreadAttributes, SIZE_T dwStackSize, LPTHREAD_START_ROUTINE lpStartAddress, LPVOID lpParameter, DWORD dwCreationFlags, DWORD *lpThreadId) {
    (void)lpThreadAttributes;
    (void)dwStackSize;
    (void)dwCreationFlags;
    (void)lpThreadId;
    if (!lpStartAddress) return NULL;

    WinThreadStart *st = (WinThreadStart *)malloc(sizeof(WinThreadStart));
    if (!st) return NULL;
    st->fn = lpStartAddress;
    st->arg = lpParameter;

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, win_thread_stub, st) != 0) {
        pthread_attr_destroy(&attr);
        free(st);
        return NULL;
    }
    pthread_attr_destroy(&attr);
    return (HANDLE)(intptr_t)1;
}

BOOL CloseHandle(HANDLE hObject) {
    (void)hObject;
    return TRUE;
}

int MessageBoxA(HANDLE hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType) {
    (void)hWnd;
    const char *t = lpCaption ? lpCaption : "";
    const char *m = lpText ? lpText : "";
    fprintf(stderr, "[MessageBox] %s: %s\n", t, m);
    if (g_win_compat_msgbox) {
        return g_win_compat_msgbox(t, m, uType);
    }
    if ((uType & 0x0Fu) == MB_YESNO) return IDNO;
    return IDOK;
}

int _putenv(const char *string) {
    if (!string) return -1;
    const char *eq = strchr(string, '=');
    if (!eq) return -1;
    size_t klen = (size_t)(eq - string);
    char name[256];
    if (klen >= sizeof(name)) return -1;
    memcpy(name, string, klen);
    name[klen] = '\0';
    return setenv(name, eq + 1, 1);
}

DWORD GetModuleFileNameA(HANDLE hModule, LPSTR lpFilename, DWORD nSize) {
    (void)hModule;
    if (!lpFilename || nSize == 0) return 0;
    ssize_t len = readlink("/proc/self/exe", lpFilename, nSize - 1);
    if (len >= 0) {
        lpFilename[len] = '\0';
        return (DWORD)len;
    }
    lpFilename[0] = '\0';
    return 0;
}

#endif /* !_WIN32 */
