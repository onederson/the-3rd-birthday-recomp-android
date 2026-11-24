#include "win_compat.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>

int main(void) {
    /* 1. dir inexistente -> INVALID_HANDLE_VALUE */
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("non_existent_dir_12345/*", &fd);
    assert(h == INVALID_HANDLE_VALUE);

    /* 2. CreateDirectoryA duas vezes -> TRUE depois FALSE */
    const char *test_dir = "tmp_test_dir";
    RemoveDirectoryA(test_dir);
    BOOL c1 = CreateDirectoryA(test_dir, NULL);
    assert(c1 == TRUE);
    BOOL c2 = CreateDirectoryA(test_dir, NULL);
    assert(c2 == FALSE);

    /* 3. dir/*.txt com 2 arquivos .txt e 1 .bin -> 2 matches */
    FILE *f1 = fopen("tmp_test_dir/a.txt", "w"); if (f1) { fputs("a", f1); fclose(f1); }
    FILE *f2 = fopen("tmp_test_dir/b.txt", "w"); if (f2) { fputs("b", f2); fclose(f2); }
    FILE *f3 = fopen("tmp_test_dir/c.bin", "w"); if (f3) { fputs("c", f3); fclose(f3); }

    int count = 0;
    h = FindFirstFileA("tmp_test_dir/*.txt", &fd);
    assert(h != INVALID_HANDLE_VALUE);
    do {
        count++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    assert(count == 2);

    /* Cleanup */
    DeleteFileA("tmp_test_dir/a.txt");
    DeleteFileA("tmp_test_dir/b.txt");
    DeleteFileA("tmp_test_dir/c.bin");
    RemoveDirectoryA(test_dir);

    /* 4. QueryPerformanceCounter monotono */
    LARGE_INTEGER q1, q2;
    QueryPerformanceCounter(&q1);
    for (volatile int i = 0; i < 1000; i++) {}
    QueryPerformanceCounter(&q2);
    assert(q2.QuadPart >= q1.QuadPart);

    return 0;
}
