/* Win32 fiber API (ConvertThreadToFiber / CreateFiberEx / SwitchToFiber / DeleteFiber) for
 * non-Windows hosts, used by sched.c to run each guest thread on its own stack.
 *
 * Bionic has no makecontext/swapcontext, so the switch is a small assembly routine that saves the
 * AAPCS64 callee-saved registers (x19-x30, d8-d15) on the current stack, stores sp, loads the
 * target's sp and restores. A new fiber's stack is seeded so the first switch "returns" into
 * sr_fiber_entry, which calls the start routine with its parameter (x19 = routine, x20 = param).
 *
 * Stacks are mmap'ed with MAP_NORESERVE (the reserve size; pages commit on first touch, like the
 * Windows commit/reserve pair) with a guard page at the low end, so an overflow faults instead of
 * silently corrupting another fiber's stack.
 *
 * Fibers are per thread, as on Windows: the scheduler runs on one host thread. */
#ifndef _WIN32
#include "win_compat.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if !defined(__aarch64__)
#error "fiber_posix.c: only arm64 is implemented"
#endif

typedef struct SrFiber {
    void   *sp;           /* saved stack pointer while not running */
    void   *map;          /* mmap base (guard page included); NULL for a converted thread */
    size_t  map_size;
    LPFIBER_START_ROUTINE fn;
    void   *param;
} SrFiber;

static __thread SrFiber *t_current;

/* void sr_fiber_switch(void **save_sp, void *new_sp) */
void sr_fiber_switch(void **save_sp, void *new_sp);
void sr_fiber_entry(void);

__asm__(
    ".text\n"
    ".p2align 4\n"
    ".global sr_fiber_switch\n"
    ".type sr_fiber_switch, %function\n"
    "sr_fiber_switch:\n"
    "    sub  sp, sp, #160\n"
    "    stp  x19, x20, [sp, #0]\n"
    "    stp  x21, x22, [sp, #16]\n"
    "    stp  x23, x24, [sp, #32]\n"
    "    stp  x25, x26, [sp, #48]\n"
    "    stp  x27, x28, [sp, #64]\n"
    "    stp  x29, x30, [sp, #80]\n"
    "    stp  d8,  d9,  [sp, #96]\n"
    "    stp  d10, d11, [sp, #112]\n"
    "    stp  d12, d13, [sp, #128]\n"
    "    stp  d14, d15, [sp, #144]\n"
    "    mov  x9, sp\n"
    "    str  x9, [x0]\n"
    "    mov  sp, x1\n"
    "    ldp  x19, x20, [sp, #0]\n"
    "    ldp  x21, x22, [sp, #16]\n"
    "    ldp  x23, x24, [sp, #32]\n"
    "    ldp  x25, x26, [sp, #48]\n"
    "    ldp  x27, x28, [sp, #64]\n"
    "    ldp  x29, x30, [sp, #80]\n"
    "    ldp  d8,  d9,  [sp, #96]\n"
    "    ldp  d10, d11, [sp, #112]\n"
    "    ldp  d12, d13, [sp, #128]\n"
    "    ldp  d14, d15, [sp, #144]\n"
    "    add  sp, sp, #160\n"
    "    ret\n"
    ".size sr_fiber_switch, .-sr_fiber_switch\n"
    "\n"
    ".p2align 4\n"
    ".global sr_fiber_entry\n"
    ".type sr_fiber_entry, %function\n"
    "sr_fiber_entry:\n"
    "    mov  x29, #0\n"              /* end of the frame chain for unwinders */
    "    mov  x0, x20\n"
    "    blr  x19\n"
    "    bl   sr_fiber_returned\n"    /* noreturn */
    "    brk  #0\n"
    ".size sr_fiber_entry, .-sr_fiber_entry\n"
);

/* On Windows a fiber routine that returns ends the whole thread. sched.c's fiber_proc never
 * returns; if one does, stop loudly rather than run off the stack. */
void sr_fiber_returned(void) {
    fprintf(stderr, "fiber_posix: a fiber start routine returned (not allowed)\n");
    fflush(stderr);
    abort();
}

LPVOID ConvertThreadToFiber(LPVOID param) {
    if (t_current) return t_current;            /* Windows fails here; be lenient, same fiber */
    SrFiber *f = (SrFiber *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->param = param;
    t_current = f;
    return f;
}

LPVOID CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE fn, LPVOID param) {
    (void)flags;
    long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0) pg = 4096;
    size_t size = reserve > commit ? reserve : commit;
    if (size < (size_t)64 * 1024) size = (size_t)64 * 1024;
    size = (size + (size_t)pg - 1) & ~((size_t)pg - 1);
    size_t total = size + (size_t)pg;           /* + guard page */
    SrFiber *f = (SrFiber *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    void *m = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) { free(f); return NULL; }
    if (mprotect(m, (size_t)pg, PROT_NONE) != 0) { munmap(m, total); free(f); return NULL; }
    f->map = m; f->map_size = total; f->fn = fn; f->param = param;

    /* Seed the frame sr_fiber_switch restores: 160 bytes, 16-byte aligned. */
    uintptr_t top = ((uintptr_t)m + total) & ~(uintptr_t)15;
    uint64_t *frame = (uint64_t *)(top - 160);
    memset(frame, 0, 160);
    frame[0] = (uint64_t)(uintptr_t)fn;         /* x19 */
    frame[1] = (uint64_t)(uintptr_t)param;      /* x20 */
    frame[10] = 0;                              /* x29 */
    frame[11] = (uint64_t)(uintptr_t)sr_fiber_entry;   /* x30: first "return" target */
    f->sp = frame;
    return f;
}

void SwitchToFiber(LPVOID target) {
    SrFiber *to = (SrFiber *)target;
    SrFiber *from = t_current;
    if (!to || !from) {
        fprintf(stderr, "fiber_posix: SwitchToFiber without ConvertThreadToFiber (from=%p to=%p)\n",
                (void *)from, (void *)to);
        abort();
    }
    if (to == from) return;
    t_current = to;
    sr_fiber_switch(&from->sp, to->sp);
    /* resumed: whoever switched back already set t_current to us */
}

void DeleteFiber(LPVOID fiber) {
    SrFiber *f = (SrFiber *)fiber;
    if (!f) return;
    if (f == t_current) {                       /* Windows: deleting the running fiber exits the thread */
        fprintf(stderr, "fiber_posix: DeleteFiber on the running fiber\n");
        abort();
    }
    if (f->map) munmap(f->map, f->map_size);
    free(f);
}

LPVOID GetCurrentFiber(void) { return t_current; }
#endif /* !_WIN32 */
