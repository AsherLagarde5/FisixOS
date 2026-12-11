/* test6: a real x86_64 UEFI PE application, run by fx86 as a guest
 * (docs/WINDOWS.md Stage 1). Entry (MS x64 ABI): RCX=ImageHandle,
 * RDX=SystemTable. Uses the guest UEFI services through their
 * function pointers, like a real bootloader does:
 *   ConOut->OutputString (called through memory: call *8(%rcx))
 *   BootServices->AllocatePages, ->GetMemoryMap, ->ExitBootServices
 * Returns EFI_SUCCESS (exit code 0 via the HLT return sentinel).
 * Exit code 99 means a check failed. */
    .text
    .globl _start
_start:
    mov %rcx, %r13
    mov %rdx, %rbx
    # ConOut->OutputString("HELLO FROM PE\r\n")
    mov 64(%rbx), %rcx
    lea msg(%rip), %rdx
    call *8(%rcx)
    cmp $0, %rax
    jne fail
    mov 96(%rbx), %r12
    # BootServices->AllocatePages(AnyPages, Conventional, 1, &page)
    mov 40(%r12), %rax
    mov $0, %rcx
    mov $7, %rdx
    mov $1, %r8
    lea page(%rip), %r9
    call *%rax
    cmp $0, %rax
    jne fail
    mov page(%rip), %rax
    cmp $0, %rax
    je fail
    # BootServices->GetMemoryMap(&mapsize, map, &key, &descsize, &descver)
    mov 56(%r12), %r10
    lea mapsize(%rip), %rcx
    lea map(%rip), %rdx
    lea key(%rip), %r8
    lea descsize(%rip), %r9
    sub $48, %rsp
    lea descver(%rip), %rax
    mov %rax, 32(%rsp)
    call *%r10
    add $48, %rsp
    cmp $0, %rax
    jne fail
    mov descver(%rip), %eax
    cmp $1, %eax
    jne fail
    mov mapsize(%rip), %eax
    cmp $40, %eax
    jne fail
    # BootServices->ExitBootServices(ImageHandle, MapKey)
    mov 232(%r12), %rax
    mov %r13, %rcx
    mov key(%rip), %rdx
    call *%rax
    cmp $0, %rax
    jne fail
    xor %eax, %eax
    ret
fail:
    mov $99, %rdi
    mov $60, %rax
    syscall
msg:
    .word 0x48, 0x45, 0x4C, 0x4C, 0x4F, 0x20, 0x46, 0x52
    .word 0x4F, 0x4D, 0x20, 0x50, 0x45, 0x0D, 0x0A, 0x00
page:
    .quad 0
mapsize:
    .quad 256
map:
    .space 256
key:
    .quad 0
descsize:
    .quad 0
descver:
    .long 0
