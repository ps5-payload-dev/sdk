/* Copyright (C) 2024 John Törnblom

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */


/*
 * How a failure is reported.
 *
 * The console's kernel (measured at firmware 12.70) reports a failed system
 * call the FreeBSD way: carry flag set and the error number in rax; success
 * clears the carry flag. A stub must read the flag, or a failure comes back
 * as a positive number with errno untouched.
 *
 * Every stub is FreeBSD's own amd64 wrapper (lib/libc/amd64/SYS.h,
 * RSYSCALL): "syscall; jb <error>; ret", and the error path is FreeBSD's
 * cerror (lib/libc/amd64/sys/cerror.S): errno = rax, return -1 (rax and rdx).
 *
 * Special cases (vfork and ptrace as FreeBSD's lib/libc/amd64/sys/ has them):
 *   vfork   FreeBSD's vfork.S: the return address is taken off the stack
 *           before the call (the child runs on the parent's stack) and jumped
 *           to afterwards.
 *   ptrace  FreeBSD's ptrace.S: errno is cleared first, because -1 can be a
 *           valid result (PT_READ_D and the like).
 *   clock_nanosleep, posix_fallocate, posix_fadvise: return the error
 *           number, as POSIX says (see the wrappers below).
 *   fork, rfork, sbrk (69), reboot, setlogin: plain, with the error check.
 *
 * eaccess (376) and faccessat (489) are hidden entries here; the public
 * functions are in faccessat.c, which falls back to a check of its own when
 * the kernel answers ENOSYS (measured on the console, firmware 12.70).
 *
 * Not known: what the stubs numbered 532 to 549 do on the console. They
 * have the same error check, but they are calls from FreeBSD's later tables
 * at numbers Sony may use for its own calls. 241 to 247 and 531 are later
 * calls too (unimplemented in FreeBSD 9.0's table); at firmware 12.70, 241,
 * 243, 244 and 531 answer ENOSYS.
 *
 * Each stub is file-scope assembly in its own section .text.<name>, one
 * section per function as a compiled C function would have, so that linking
 * and section garbage collection work per stub, and no compiler prologue can
 * land in front of the code. Each has a plain unwind entry (.cfi_startproc
 * / .cfi_endproc); vfork has none, because its return address is in rsi,
 * not on the stack, for most of it.
 */

#include <sys/types.h>
#include <sys/ptrace.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>


/*
 * The error path: FreeBSD's cerror. Reached by a jump from a stub, so the
 * stack is as it was on entry to the stub (the return address on top); the
 * push makes it 16-byte aligned for the call.
 */
__asm__(
  "  .pushsection .text.__sdk_syscall_error,\"ax\",@progbits\n"
  "  .globl __sdk_syscall_error\n"
  "  .hidden __sdk_syscall_error\n"
  "  .type __sdk_syscall_error,@function\n"
  "__sdk_syscall_error:\n"
  "  .cfi_startproc\n"
  "  pushq %rax\n"
  "  .cfi_adjust_cfa_offset 8\n"
  "  call *__error@GOTPCREL(%rip)\n"
  "  popq %rcx\n"
  "  .cfi_adjust_cfa_offset -8\n"
  "  movl %ecx, (%rax)\n"
  "  movq $-1, %rax\n"
  "  movq $-1, %rdx\n"
  "  ret\n"
  "  .cfi_endproc\n"
  "  .size __sdk_syscall_error, . - __sdk_syscall_error\n"
  "  .popsection\n");


/*
 * syscall() and __syscall(): the number comes in the first argument, the
 * arguments are moved down one register and the sixth comes from the stack.
 */
#define INDIRECT(name)                                  \
__asm__(                                                \
  "  .pushsection .text." #name ",\"ax\",@progbits\n"   \
  "  .globl " #name "\n"                                \
  "  .type " #name ",@function\n"                       \
  #name ":\n"                                           \
  "  .cfi_startproc\n"                                  \
  "  movq %rdi, %rax\n"                                 \
  "  movq %rsi, %rdi\n"                                 \
  "  movq %rdx, %rsi\n"                                 \
  "  movq %rcx, %rdx\n"                                 \
  "  movq %r8, %r10\n"                                  \
  "  movq %r9, %r8\n"                                   \
  "  movq 8(%rsp), %r9\n"                               \
  "  syscall\n"                                         \
  "  jb __sdk_syscall_error\n"                          \
  "  ret\n"                                             \
  "  .cfi_endproc\n"                                    \
  "  .size " #name ", . - " #name "\n"                  \
  "  .popsection\n");

/* A system call with its number fixed: FreeBSD's RSYSCALL. */
#define STUB(name, num)                                 \
__asm__(                                                \
  "  .pushsection .text." #name ",\"ax\",@progbits\n"   \
  "  .globl " #name "\n"                                \
  "  .type " #name ",@function\n"                       \
  #name ":\n"                                           \
  "  .cfi_startproc\n"                                  \
  "  movq $" #num ", %rax\n"                            \
  "  movq %rcx, %r10\n"                                 \
  "  syscall\n"                                         \
  "  jb __sdk_syscall_error\n"                          \
  "  ret\n"                                             \
  "  .cfi_endproc\n"                                    \
  "  .size " #name ", . - " #name "\n"                  \
  "  .popsection\n");

/* The same, for a hidden entry that a C wrapper below calls. */
#define HIDDEN_STUB(name, num)                          \
__asm__(                                                \
  "  .pushsection .text." #name ",\"ax\",@progbits\n"   \
  "  .globl " #name "\n"                                \
  "  .hidden " #name "\n"                               \
  "  .type " #name ",@function\n"                       \
  #name ":\n"                                           \
  "  .cfi_startproc\n"                                  \
  "  movq $" #num ", %rax\n"                            \
  "  movq %rcx, %r10\n"                                 \
  "  syscall\n"                                         \
  "  jb __sdk_syscall_error\n"                          \
  "  ret\n"                                             \
  "  .cfi_endproc\n"                                    \
  "  .size " #name ", . - " #name "\n"                  \
  "  .popsection\n");


INDIRECT(syscall)
INDIRECT(__syscall)


/* FreeBSD's ptrace.S: clear errno, then the call. */
HIDDEN_STUB(__sdk_sys_ptrace, 26)
__attribute__((visibility("hidden")))
int __sdk_sys_ptrace(int, pid_t, caddr_t, int);

int
ptrace(int request, pid_t pid, caddr_t addr, int data) {
  errno = 0;
  return __sdk_sys_ptrace(request, pid, addr, data);
}


/*
 * Three calls that POSIX makes return the error number itself, not -1 with
 * errno: clock_nanosleep, posix_fallocate, posix_fadvise. A FreeBSD kernel
 * may give the error number as the call's success value, or report it with
 * the carry flag like any other call; the wrapper is right for both: a
 * carry-flag failure (-1 from the stub, errno set) becomes the error number,
 * anything else is passed through. (At firmware 12.70, 244 and 531 answer
 * ENOSYS, which clock_nanosleep and posix_fadvise then return.)
 */
HIDDEN_STUB(__sdk_sys_clock_nanosleep, 244)
HIDDEN_STUB(__sdk_sys_posix_fallocate, 530)
HIDDEN_STUB(__sdk_sys_posix_fadvise, 531)

__attribute__((visibility("hidden")))
int __sdk_sys_clock_nanosleep(clockid_t, int, const struct timespec *,
                              struct timespec *);
__attribute__((visibility("hidden")))
int __sdk_sys_posix_fallocate(int, off_t, off_t);
__attribute__((visibility("hidden")))
int __sdk_sys_posix_fadvise(int, off_t, off_t, int);

int
clock_nanosleep(clockid_t clock_id, int flags, const struct timespec *rqtp,
                struct timespec *rmtp) {
  int r = __sdk_sys_clock_nanosleep(clock_id, flags, rqtp, rmtp);
  return r == -1 ? errno : r;
}

int
posix_fallocate(int fd, off_t offset, off_t len) {
  int r = __sdk_sys_posix_fallocate(fd, offset, len);
  return r == -1 ? errno : r;
}

int
posix_fadvise(int fd, off_t offset, off_t len, int advice) {
  int r = __sdk_sys_posix_fadvise(fd, offset, len, advice);
  return r == -1 ? errno : r;
}


/*
 * FreeBSD's vfork.S. The child runs on the parent's stack until it calls
 * exec or _exit, so the return address is kept in rsi (which the kernel
 * preserves) and not on the stack.
 */
__asm__(
  "  .pushsection .text.vfork,\"ax\",@progbits\n"
  "  .globl vfork\n"
  "  .type vfork,@function\n"
  "vfork:\n"
  "  popq %rsi\n"
  "  movq $66, %rax\n"
  "  movq %rcx, %r10\n"
  "  syscall\n"
  "  jb 1f\n"
  "  jmp *%rsi\n"
  "1:\n"
  "  pushq %rsi\n"
  "  jmp __sdk_syscall_error\n"
  "  .size vfork, . - vfork\n"
  "  .popsection\n");


STUB(fork, 2)
STUB(wait4, 7)
STUB(link, 9)
STUB(fchdir, 13)
STUB(mknod, 14)
STUB(chown, 16)
STUB(dup, 41)
STUB(ktrace, 45)
STUB(setlogin, 50)
STUB(acct, 51)
STUB(reboot, 55)
STUB(revoke, 56)
STUB(symlink, 57)
STUB(readlink, 58)
STUB(umask, 60)
STUB(chroot, 61)
STUB(sbrk, 69)
STUB(sstk, 70)
STUB(vadvise, 72)
STUB(getpgrp, 81)
STUB(setpgid, 82)
STUB(swapon, 85)
STUB(fchown, 123)
STUB(mkfifo, 132)
STUB(adjtime, 140)
STUB(setsid, 147)
STUB(quotactl, 148)
STUB(nlm_syscall, 154)
STUB(nfssvc, 155)
STUB(lgetfh, 160)
STUB(getfh, 161)
STUB(rtprio, 166)
STUB(semsys, 169)
STUB(msgsys, 170)
STUB(shmsys, 171)
STUB(setfib, 175)
STUB(ntp_adjtime, 176)
STUB(setgid, 181)
STUB(pathconf, 191)
STUB(fpathconf, 192)
STUB(undelete, 205)
STUB(getpgid, 207)
STUB(semget, 221)
STUB(semop, 222)
STUB(msgget, 225)
STUB(msgsnd, 226)
STUB(msgrcv, 227)
STUB(shmat, 228)
STUB(shmdt, 230)
STUB(shmget, 231)
STUB(ffclock_getcounter, 241)
STUB(ffclock_setestimate, 242)
STUB(ffclock_getestimate, 243)
STUB(clock_getcpuclockid2, 247)
STUB(ntp_gettime, 248)
STUB(minherit, 250)
STUB(rfork, 251)
STUB(lchown, 254)
STUB(aio_read, 255)
STUB(aio_write, 256)
STUB(lio_listio, 257)
STUB(lchmod, 274)
STUB(lutimes, 276)
STUB(nstat, 278)
STUB(nfstat, 279)
STUB(nlstat, 280)
STUB(fhopen, 298)
STUB(fhstat, 299)
STUB(modnext, 300)
STUB(modstat, 301)
STUB(modfnext, 302)
STUB(modfind, 303)
STUB(kldload, 304)
STUB(kldunload, 305)
STUB(kldfind, 306)
STUB(kldnext, 307)
STUB(kldstat, 308)
STUB(kldfirstmod, 309)
STUB(setresuid, 311)
STUB(setresgid, 312)
STUB(aio_return, 314)
STUB(aio_suspend, 315)
STUB(aio_cancel, 316)
STUB(aio_error, 317)
STUB(yield, 321)
STUB(utrace, 335)
STUB(kldsym, 337)
STUB(jail, 338)
STUB(nnpfs_syscall, 339)
STUB(__acl_get_file, 347)
STUB(__acl_set_file, 348)
STUB(__acl_get_fd, 349)
STUB(__acl_set_fd, 350)
STUB(__acl_delete_file, 351)
STUB(__acl_delete_fd, 352)
STUB(__acl_aclcheck_file, 353)
STUB(__acl_aclcheck_fd, 354)
STUB(extattrctl, 355)
STUB(extattr_set_file, 356)
STUB(extattr_get_file, 357)
STUB(extattr_delete_file, 358)
STUB(aio_waitcomplete, 359)
STUB(getresuid, 360)
STUB(getresgid, 361)
STUB(extattr_set_fd, 371)
STUB(extattr_get_fd, 372)
STUB(extattr_delete_fd, 373)
STUB(__setugid, 374)
HIDDEN_STUB(__sdk_sys_eaccess, 376)	/* eaccess: libc/faccessat.c */
STUB(afs3_syscall, 377)
STUB(__mac_get_proc, 384)
STUB(__mac_set_proc, 385)
STUB(__mac_get_fd, 386)
STUB(__mac_get_file, 387)
STUB(__mac_set_fd, 388)
STUB(__mac_set_file, 389)
STUB(kenv, 390)
STUB(lchflags, 391)
STUB(mac_syscall, 394)
STUB(getfsstat, 395)
STUB(statfs, 396)
STUB(fstatfs, 397)
STUB(fhstatfs, 398)
STUB(__mac_get_pid, 409)
STUB(__mac_get_link, 410)
STUB(__mac_set_link, 411)
STUB(extattr_set_link, 412)
STUB(extattr_get_link, 413)
STUB(extattr_delete_link, 414)
STUB(__mac_execve, 415)
STUB(swapoff, 424)
STUB(__acl_get_link, 425)
STUB(__acl_set_link, 426)
STUB(__acl_delete_link, 427)
STUB(__acl_aclcheck_link, 428)
STUB(thr_create, 430)
STUB(thr_exit, 431)
STUB(thr_self, 432)
STUB(thr_kill, 433)
STUB(jail_attach, 436)
STUB(extattr_list_fd, 437)
STUB(extattr_list_file, 438)
STUB(extattr_list_link, 439)
STUB(thr_suspend, 442)
STUB(thr_wake, 443)
STUB(kldunloadf, 444)
STUB(audit, 445)
STUB(auditon, 446)
STUB(getauid, 447)
STUB(setauid, 448)
STUB(getaudit, 449)
STUB(setaudit, 450)
STUB(getaudit_addr, 451)
STUB(setaudit_addr, 452)
STUB(auditctl, 453)
STUB(thr_new, 455)
STUB(kmq_open, 457)
STUB(kmq_setattr, 458)
STUB(kmq_timedreceive, 459)
STUB(kmq_timedsend, 460)
STUB(kmq_notify, 461)
STUB(kmq_unlink, 462)
STUB(abort2, 463)
STUB(thr_set_name, 464)
STUB(aio_fsync, 465)
STUB(sctp_peeloff, 471)
STUB(sctp_generic_sendmsg, 472)
STUB(sctp_generic_sendmsg_iov, 473)
STUB(sctp_generic_recvmsg, 474)
STUB(thr_kill2, 481)
STUB(cpuset, 484)
STUB(cpuset_setid, 485)
HIDDEN_STUB(__sdk_sys_faccessat, 489)	/* faccessat: libc/faccessat.c */
STUB(fchmodat, 490)
STUB(fchownat, 491)
STUB(fexecve, 492)
STUB(fstatat, 493)
STUB(futimesat, 494)
STUB(linkat, 495)
STUB(mkdirat, 496)
STUB(mkfifoat, 497)
STUB(mknodat, 498)
STUB(openat, 499)
STUB(readlinkat, 500)
STUB(renameat, 501)
STUB(symlinkat, 502)
STUB(unlinkat, 503)
STUB(posix_openpt, 504)
STUB(gssd_syscall, 505)
STUB(jail_get, 506)
STUB(jail_set, 507)
STUB(jail_remove, 508)
STUB(closefrom, 509)
STUB(semctl, 510)
STUB(msgctl, 511)
STUB(shmctl, 512)
STUB(lpathconf, 513)
STUB(__cap_rights_get, 515)
STUB(cap_enter, 516)
STUB(cap_getmode, 517)
STUB(pdfork, 518)
STUB(pdkill, 519)
STUB(pdgetpid, 520)
STUB(getloginclass, 523)
STUB(setloginclass, 524)
STUB(rctl_get_racct, 525)
STUB(rctl_get_rules, 526)
STUB(rctl_get_limits, 527)
STUB(rctl_add_rule, 528)
STUB(rctl_remove_rule, 529)
STUB(wait6, 532)
STUB(cap_rights_limit, 533)
STUB(cap_ioctls_limit, 534)
STUB(cap_ioctls_get, 535)
STUB(cap_fcntls_limit, 536)
STUB(cap_fcntls_get, 537)
STUB(bindat, 538)
STUB(connectat, 539)
STUB(chflagsat, 540)
STUB(aio_mlock, 543)
STUB(procctl, 544)
STUB(ppoll, 545)
STUB(futimens, 546)
STUB(utimensat, 547)
STUB(numa_getaffinity, 548)
STUB(numa_setaffinity, 549)
