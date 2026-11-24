#ifndef PSP_RECOMP_WIN_COMPAT_H
#define PSP_RECOMP_WIN_COMPAT_H

#ifndef _WIN32

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <errno.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Basic Win32 types */
typedef uint32_t      DWORD;
typedef int           BOOL;
typedef void         *HANDLE;
typedef int32_t       LONG;
typedef int64_t       LONG64;
typedef int64_t       LONGLONG;
typedef uint32_t      UINT;
typedef uint16_t      WORD;
typedef uint8_t       BYTE;
typedef void         *LPVOID;
typedef const char   *LPCSTR;
typedef char         *LPSTR;
typedef size_t        SIZE_T;
typedef intptr_t      INT_PTR;
typedef uintptr_t     UINT_PTR;
typedef uintptr_t     ULONG_PTR;
typedef uintptr_t     DWORD_PTR;
typedef uint64_t      ULONGLONG;
typedef void         *HWND;
typedef void         *HMODULE;

typedef union _LARGE_INTEGER {
    struct {
        DWORD LowPart;
        LONG  HighPart;
    };
    struct {
        DWORD LowPart;
        LONG  HighPart;
    } u;
    int64_t QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

#define MAX_PATH 260
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_NORMAL    0x00000080u
#define FILE_ATTRIBUTE_DIRECTORY 0x00000010u

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

#define WINAPI
#define CALLBACK
#define __stdcall

#ifndef __declspec
#define __declspec(x) __attribute__((visibility("default")))
#endif

/* File time and system time */
typedef struct _FILETIME {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} FILETIME, *LPFILETIME;

typedef struct _SYSTEMTIME {
    WORD wYear;
    WORD wMonth;
    WORD wDayOfWeek;
    WORD wDay;
    WORD wHour;
    WORD wMinute;
    WORD wSecond;
    WORD wMilliseconds;
} SYSTEMTIME, *LPSYSTEMTIME;

typedef struct _WIN32_FIND_DATAA {
    DWORD    dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD    nFileSizeHigh;
    DWORD    nFileSizeLow;
    DWORD    dwReserved0;
    DWORD    dwReserved1;
    char     cFileName[MAX_PATH];
    char     cAlternateFileName[14];
} WIN32_FIND_DATAA, *LPWIN32_FIND_DATAA;

typedef enum _GET_FILEEX_INFO_LEVELS {
    GetFileExInfoStandard
} GET_FILEEX_INFO_LEVELS;

typedef struct _WIN32_FILE_ATTRIBUTE_DATA {
    DWORD    dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD    nFileSizeHigh;
    DWORD    nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA, *LPWIN32_FILE_ATTRIBUTE_DATA;

#define MOVEFILE_REPLACE_EXISTING 0x00000001u
#define MOVEFILE_WRITE_THROUGH    0x00000008u

#define ERROR_FILE_NOT_FOUND 2u
#define ERROR_DIR_NOT_EMPTY  145u
#define ERROR_ALREADY_EXISTS 183u

#define MB_OK          0x00000000u
#define MB_OKCANCEL    0x00000001u
#define MB_YESNO       0x00000004u
#define MB_ICONERROR   0x00000010u

#define IDOK     1
#define IDCANCEL 2
#define IDYES    6
#define IDNO     7

extern int (*g_win_compat_msgbox)(const char *title, const char *text, unsigned flags);

/* POSIX mapping for stdio/string extensions */
#define _fseeki64 fseeko
#define _ftelli64 ftello
#define _stricmp  strcasecmp
#define _strnicmp strncasecmp
#define _snprintf snprintf

/* Fibers (prototypes only - implemented in fiber_posix.c) */
typedef void (WINAPI *LPFIBER_START_ROUTINE)(LPVOID);
LPVOID ConvertThreadToFiber(LPVOID lpParameter);
LPVOID CreateFiberEx(SIZE_T dwStackCommitSize, SIZE_T dwStackReserveSize, DWORD dwFlags, LPFIBER_START_ROUTINE lpStartAddress, LPVOID lpParameter);
void SwitchToFiber(LPVOID lpFiber);
void DeleteFiber(LPVOID lpFiber);
LPVOID GetCurrentFiber(void);

/* Threads */
typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(LPVOID lpThreadParameter);
HANDLE CreateThread(void *lpThreadAttributes, SIZE_T dwStackSize, LPTHREAD_START_ROUTINE lpStartAddress, LPVOID lpParameter, DWORD dwCreationFlags, DWORD *lpThreadId);
BOOL CloseHandle(HANDLE hObject);

/* Synchronization / Interlocked builtins */
static inline LONG InterlockedIncrement(volatile LONG *Addend) {
    return __atomic_add_fetch(Addend, 1, __ATOMIC_SEQ_CST);
}
static inline LONG64 InterlockedIncrement64(volatile LONG64 *Addend) {
    return __atomic_add_fetch(Addend, 1, __ATOMIC_SEQ_CST);
}
static inline LONG InterlockedDecrement(volatile LONG *Addend) {
    return __atomic_sub_fetch(Addend, 1, __ATOMIC_SEQ_CST);
}
static inline LONG64 InterlockedDecrement64(volatile LONG64 *Addend) {
    return __atomic_sub_fetch(Addend, 1, __ATOMIC_SEQ_CST);
}
static inline LONG InterlockedExchange(volatile LONG *Target, LONG Value) {
    return __atomic_exchange_n(Target, Value, __ATOMIC_SEQ_CST);
}
static inline LONG InterlockedOr(volatile LONG *Target, LONG Value) {
    return __atomic_fetch_or(Target, Value, __ATOMIC_SEQ_CST);
}

/* Critical section stubs (used by audio.c) */
typedef struct { void *dummy; } CRITICAL_SECTION;
static inline void InitializeCriticalSection(CRITICAL_SECTION *cs) { (void)cs; }
static inline void EnterCriticalSection(CRITICAL_SECTION *cs) { (void)cs; }
static inline void LeaveCriticalSection(CRITICAL_SECTION *cs) { (void)cs; }
static inline void DeleteCriticalSection(CRITICAL_SECTION *cs) { (void)cs; }

/* WinMM waveOut stubs (used by audio.c) */
typedef void *HWAVEOUT;
typedef struct {
    char     *lpData;
    DWORD     dwBufferLength;
    DWORD     dwBytesRecorded;
    DWORD_PTR dwUser;
    DWORD     dwFlags;
    DWORD     dwLoops;
    void     *lpNext;
    DWORD_PTR reserved;
} WAVEHDR;

typedef struct {
    WORD      wFormatTag;
    WORD      nChannels;
    DWORD     nSamplesPerSec;
    DWORD     nAvgBytesPerSec;
    WORD      nBlockAlign;
    WORD      wBitsPerSample;
    WORD      cbSize;
} WAVEFORMATEX;

#define WAVE_FORMAT_PCM 1
#define WAVE_MAPPER     ((UINT)-1)
#define CALLBACK_EVENT  0x00050000l
#define MMSYSERR_NOERROR 0
#define WHDR_DONE       0x00000001

static inline int waveOutOpen(HWAVEOUT *phwo, UINT uDeviceID, const WAVEFORMATEX *pwfx, DWORD_PTR dwCallback, DWORD_PTR dwInstance, DWORD fdwOpen) {
    (void)phwo; (void)uDeviceID; (void)pwfx; (void)dwCallback; (void)dwInstance; (void)fdwOpen;
    return -1;
}
static inline int waveOutPrepareHeader(HWAVEOUT hwo, WAVEHDR *pwh, UINT cbwh) {
    (void)hwo; (void)pwh; (void)cbwh;
    return 0;
}
static inline int waveOutWrite(HWAVEOUT hwo, WAVEHDR *pwh, UINT cbwh) {
    (void)hwo; (void)pwh; (void)cbwh;
    return 0;
}

static inline HANDLE CreateEventA(void *sa, BOOL bManualReset, BOOL bInitialState, const char *lpName) {
    (void)sa; (void)bManualReset; (void)bInitialState; (void)lpName;
    return (HANDLE)(intptr_t)1;
}
static inline BOOL SetEvent(HANDLE hEvent) {
    (void)hEvent;
    return TRUE;
}
static inline DWORD WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds) {
    (void)hHandle; (void)dwMilliseconds;
    return 0;
}

/* File and directory functions */
HANDLE FindFirstFileA(LPCSTR lpFileName, LPWIN32_FIND_DATAA lpFindFileData);
BOOL   FindNextFileA(HANDLE hFindFile, LPWIN32_FIND_DATAA lpFindFileData);
BOOL   FindClose(HANDLE hFindFile);

BOOL  CreateDirectoryA(LPCSTR lpPathName, void *lpSecurityAttributes);
int   _mkdir(const char *path);
BOOL  RemoveDirectoryA(LPCSTR lpPathName);
BOOL  DeleteFileA(LPCSTR lpFileName);
BOOL  MoveFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName);
BOOL  MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
BOOL  CopyFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, BOOL bFailIfExists);
DWORD GetFileAttributesA(LPCSTR lpFileName);
BOOL  GetFileAttributesExA(LPCSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInformation);
DWORD GetLastError(void);

/* Timing */
void      Sleep(DWORD dwMilliseconds);
BOOL      QueryPerformanceFrequency(LARGE_INTEGER *lpFrequency);
BOOL      QueryPerformanceCounter(LARGE_INTEGER *lpPerformanceCount);
ULONGLONG GetTickCount64(void);
int       timeBeginPeriod(UINT uPeriod);
int       timeEndPeriod(UINT uPeriod);
void      GetLocalTime(LPSYSTEMTIME lpSystemTime);
void      GetSystemTimeAsFileTime(LPFILETIME lpSystemTimeAsFileTime);
BOOL      FileTimeToSystemTime(const FILETIME *lpFileTime, LPSYSTEMTIME lpSystemTime);
BOOL      FileTimeToLocalFileTime(const FILETIME *lpFileTime, LPFILETIME lpLocalFileTime);
LONG      CompareFileTime(const FILETIME *lpFileTime1, const FILETIME *lpFileTime2);

/* Environment and system */
int   MessageBoxA(HANDLE hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType);
int   _putenv(const char *string);
DWORD GetModuleFileNameA(HANDLE hModule, LPSTR lpFilename, DWORD nSize);

/* fopen that accepts Windows '\' separators (the runtime builds paths like
 * "memstick\PSP\SAVEDATA\..." and opens them with plain fopen) */
FILE *wc_fopen(const char *path, const char *mode);
#if !defined(__cplusplus) && !defined(WIN_COMPAT_IMPL)
#define fopen wc_fopen
#endif

#ifdef __cplusplus
}
#endif

#endif /* !_WIN32 */

#endif /* PSP_RECOMP_WIN_COMPAT_H */
