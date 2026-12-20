; ============================================================================
; interrupts.asm - assembly glue required by gdt.c, idt.c and kernel.c
;
;   gdt_flush(uint32_t gdt_ptr)  - called from gdt.c
;   idt_load(uint32_t idt_ptr)   - called from idt.c
;   isr_stub_table[32]           - referenced by idt.c
;
; NOTE: these symbols were referenced by the C code but not present in the
; repository. The stack layout built here matches registers_t in kernel.c:
;   ds, edi, esi, ebp, esp, ebx, edx, ecx, eax, int_no, err_code, eip, cs, eflags
; Selectors: 0x08 = kernel code, 0x10 = kernel data (see gdt.c).
; ============================================================================

section .text

global gdt_flush
gdt_flush:
    mov  eax, [esp + 4]
    lgdt [eax]
    mov  ax, 0x10
    mov  ds, ax
    mov  es, ax
    mov  fs, ax
    mov  gs, ax
    mov  ss, ax
    jmp  0x08:.reload_cs
.reload_cs:
    ret

global idt_load
idt_load:
    mov  eax, [esp + 4]
    lidt [eax]
    ret

extern isr_handler

isr_common:
    pusha                           ; eax ecx edx ebx esp ebp esi edi
    mov  ax, ds
    push eax                        ; registers_t.ds
    mov  ax, 0x10
    mov  ds, ax
    mov  es, ax
    mov  fs, ax
    mov  gs, ax
    push esp                        ; arg: registers_t *
    call isr_handler
    add  esp, 4
    pop  eax
    mov  ds, ax
    mov  es, ax
    mov  fs, ax
    mov  gs, ax
    popa
    add  esp, 8                     ; drop int_no + err_code
    iret

%macro ISR_NOERR 1
isr_stub_%1:
    push dword 0                    ; dummy error code
    push dword %1
    jmp  isr_common
%endmacro

%macro ISR_ERR 1
isr_stub_%1:
    push dword %1                   ; CPU already pushed the error code
    jmp  isr_common
%endmacro

; Vectors that push an error code: 8, 10-14, 17, 21, 29, 30
%assign v 0
%rep 32
  %if v = 8 || (v >= 10 && v <= 14) || v = 17 || v = 21 || v = 29 || v = 30
    ISR_ERR v
  %else
    ISR_NOERR v
  %endif
  %assign v v+1
%endrep

section .data
global isr_stub_table
isr_stub_table:
%assign v 0
%rep 32
    dd isr_stub_%+v
  %assign v v+1
%endrep

section .note.GNU-stack noalloc noexec nowrite progbits
