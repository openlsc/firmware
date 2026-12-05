/* Entry of openlsc_npu (AV100). The kernel's initial stack (argc, argv, envp, auxv) is kept: loader() maps the
 * stock app_media, points the auxv at its program headers and returns app_media's _start, which then runs with
 * that same stack, so its uClibc initialises itself (TLS, stdio) and calls npu_main() in place of its main. */
    .text
    .arm
    .global _start
_start:
    mov     r4, sp
    mov     r0, sp
    bl      loader
    mov     sp, r4
    mov     r1, r0
    mov     r0, #0          @ no rtld_fini
    mov     lr, #0
    bx      r1
