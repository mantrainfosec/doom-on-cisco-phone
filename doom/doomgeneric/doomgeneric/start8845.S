/* start8845.S — minimal _start for CP-8845 binaries.
 *
 * The phone's glibc is 2.13 (old ARM __libc_start_main convention: main/argc/
 * argv/init in r0-r3, fini/rtld_fini/stack_end on the stack), but the build
 * container only has glibc-2.41 crt1.o (new all-registers convention) — mixing
 * them segfaults before main. The squashfs ships no crt objects, so we provide
 * our own: ld.so has already done TLS setup, DT_INITs (libpthread is INITFIRST,
 * so pthread works) and environ; we just call main and exit. Verified on a
 * live 65.11-7-1-17 device.
 */
    .text
    .align 2
    .global _start
_start:
    ldr  r0, [sp]          @ argc
    add  r1, sp, #4        @ argv
    add  r2, r1, r0, lsl #2
    add  r2, r2, #4        @ envp = argv + (argc+1)*4
    bic  sp, sp, #15       @ AAPCS: 16-byte aligned stack at call
    bl   main
    bl   exit
