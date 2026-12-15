/*
 * Thaw - checkpoint and restore of running QNX OS 8.0 processes.
 * arch.h: the few places that depend on the CPU architecture.
 *
 * A thread that is blocked in a kernel call is reported by the kernel with
 * its program counter just behind the instruction that entered the kernel
 * and with the argument registers still holding the call's arguments. The
 * C library's kernel-call stubs all have the same shape on x86_64:
 *
 *        mov $number, %eax
 *        syscall                 <- 2 bytes
 *        ret                     <- the kernel returns here on success
 *        ...                     <- and here, one byte later, on failure,
 *                                   with the error number in %rax
 *
 * That gives three ways to continue such a thread in a new process:
 * enter the call again, let it fail with an error, or turn it into a
 * different call.
 */
#ifndef THAW_ARCH_H
#define THAW_ARCH_H

#include <stdint.h>
#include <string.h>
#include <sys/kercalls.h>

#if defined(__X86_64__) || defined(__x86_64__)
#include <x86_64/context.h>

#define ARCH_ID            IMG_ARCH_X86_64
#define ARCH_NAME          "x86_64"
#define ARCH_TP_TLS_OFFSET 0x10         /* thread pointer + 0x10 holds the address of the thread's TLS block */
#define ARCH_SYSCALL_LEN   2
static const uint8_t arch_syscall_insn[ARCH_SYSCALL_LEN] = { 0x0f, 0x05 };
static const uint8_t arch_ret_insn = 0xc3;

typedef X86_64_CPU_REGISTERS arch_regs;

static inline uint64_t arch_pc(const void *greg) { return ((const arch_regs *)greg)->rip; }
static inline uint64_t arch_sp(const void *greg) { return ((const arch_regs *)greg)->rsp; }

/* Enter the same kernel call again when the thread resumes. */
static inline void arch_reenter(void *greg, int kercall) {
    arch_regs *r = greg;
    r->rip -= ARCH_SYSCALL_LEN;
    r->rax = (uint64_t)kercall;
}

/* Let the kernel call return the given error to its caller. */
static inline void arch_fail(void *greg, int error) {
    arch_regs *r = greg;
    r->rip += 1;
    r->rax = (uint64_t)error;
}

/*
 * SyncCondvarWait(cond, mutex) becomes SyncMutexLock(mutex): the thread
 * returns from its wait holding the mutex, which to the program is a
 * spurious wake-up, something every correct condition-variable loop handles.
 */
static inline void arch_condvar_to_mutex(void *greg) {
    arch_regs *r = greg;
    r->rdi = r->rsi;
    r->rip -= ARCH_SYSCALL_LEN;
    r->rax = __KER_SYNC_MUTEX_LOCK;
}

/*
 * A thread's id as mutexes store it contains part of the process id. A
 * thread that was stopped while locking or unlocking can hold it in a
 * general register; it gets the id it has in the new process. The first 15
 * members of the register set are the general registers.
 */
static inline void arch_rename_owner(void *greg, uint32_t old_owner, uint32_t new_owner) {
    uint64_t *reg = greg;
    for (int i = 0; i < 15; i++)
        if ((reg[i] & ~(uint64_t)0x80000000u) == old_owner) reg[i] = (reg[i] & 0x80000000u) | new_owner;
}

/*
 * Does this code address the data word at `target` directly, the way code
 * reaches a static variable of its own? On x86_64 that is done relative to
 * the instruction pointer: a ModRM byte that says so (mod 00, r/m 101), a
 * 32-bit displacement that counts from the address of the next instruction,
 * and after it at most an immediate operand of 1, 2 or 4 bytes. `code` is
 * the code as it lies in memory at address `at`.
 */
static inline int arch_code_addresses(const uint8_t *code, uint64_t len, uint64_t at, uint64_t target) {
    for (uint64_t i = 1; i + 4 <= len; i++) {
        int32_t disp;
        if ((code[i - 1] & 0xc7) != 0x05) continue;
        memcpy(&disp, code + i, sizeof disp);
        uint64_t next = at + i + 4 + (uint64_t)(int64_t)disp;
        if (next == target || next + 1 == target || next + 2 == target || next + 4 == target) return 1;
    }
    return 0;
}

#else
#error "Thaw supports x86_64 only so far (see README: porting)"
#endif

#endif
