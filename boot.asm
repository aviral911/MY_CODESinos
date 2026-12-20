; ============================================================================
; boot.asm - NEBULA-OS Multiboot 1 entry point (32-bit x86)
;
; NOTE: this file did not exist in the repository. It was written during the
; PMM work because kernel_main() had no entry code. Multiboot 1 was chosen
; because `qemu-system-i386 -kernel` and GRUB both load it natively.
; If you already have a local boot.asm that works, compare it with this one
; instead of overwriting it - the only contract is: call kernel_main(magic, mbi).
; ============================================================================

MB_MAGIC    equ 0x1BADB002
MB_FLAGS    equ 0x00000003          ; bit0: align modules on 4K, bit1: want memory info + mmap
MB_CHECKSUM equ -(MB_MAGIC + MB_FLAGS)

section .multiboot
align 4
    dd MB_MAGIC
    dd MB_FLAGS
    dd MB_CHECKSUM

section .text
global _start
extern kernel_main

_start:
    cli
    cld
    mov  esp, stack_top             ; bootloader leaves ESP undefined
    sub  esp, 8                     ; keep ESP 16-byte aligned at the call below
    push ebx                        ; arg 2: physical address of multiboot_info
    push eax                        ; arg 1: bootloader magic (0x2BADB002)
    call kernel_main
.hang:
    cli
    hlt
    jmp  .hang

section .bss
align 16
stack_bottom:
    resb 16384
stack_top:

section .note.GNU-stack noalloc noexec nowrite progbits
