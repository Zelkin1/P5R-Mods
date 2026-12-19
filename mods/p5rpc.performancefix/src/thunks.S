    .intel_syntax noprefix
    .text

# The game's constant-buffer uploaders store the slot in `rbp` (single-slot uploaders) or `rdi`
# (per-shader loops) and the buffer to bind in a local variable of their stack frame. These
# entries pass both to the C++ routines as extra arguments, after the 7 `UpdateSubresource`
# arguments.
# At entry rsp+0x28/0x30/0x38 hold the source and the two pitches, and the caller's
# [rsp+0x50] / [rsp+0x70] is at entry rsp+0x58 / rsp+0x78.

    .globl upload_trimmed_entry
upload_trimmed_entry:
    sub rsp, 0x48
    mov rax, [rsp + 0x70]
    mov [rsp + 0x20], rax
    mov eax, [rsp + 0x78]
    mov [rsp + 0x28], rax
    mov eax, [rsp + 0x80]
    mov [rsp + 0x30], rax
    mov [rsp + 0x38], rbp
    call upload_trimmed
    add rsp, 0x48
    ret

    .globl upload_small_single_entry
upload_small_single_entry:
    sub rsp, 0x58
    mov rax, [rsp + 0x80]
    mov [rsp + 0x20], rax
    mov eax, [rsp + 0x88]
    mov [rsp + 0x28], rax
    mov eax, [rsp + 0x90]
    mov [rsp + 0x30], rax
    mov [rsp + 0x38], rbp
    lea rax, [rsp + 0xB0]
    mov [rsp + 0x40], rax
    mov qword ptr [rsp + 0x48], 0
    call upload_small
    add rsp, 0x58
    ret

    .globl upload_small_loop_entry
upload_small_loop_entry:
    sub rsp, 0x58
    mov rax, [rsp + 0x80]
    mov [rsp + 0x20], rax
    mov eax, [rsp + 0x88]
    mov [rsp + 0x28], rax
    mov eax, [rsp + 0x90]
    mov [rsp + 0x30], rax
    mov [rsp + 0x38], rdi
    lea rax, [rsp + 0xD0]
    mov [rsp + 0x40], rax
    mov qword ptr [rsp + 0x48], 1
    call upload_small
    add rsp, 0x58
    ret

# The game's sound-slot release calls `criAtomExAcb_Release` with the slot at `rsi + r14`;
# `release_sound_bank` needs the slot to read its type.

    .globl release_sound_bank_entry
release_sound_bank_entry:
    lea rdx, [rsi + r14]
    jmp release_sound_bank
