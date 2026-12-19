    .intel_syntax noprefix
    .text

# The game's constant-buffer uploaders store the slot in `rbp` (single-slot uploaders) or `rdi`
# (per-shader loops) and the buffer to bind in a local variable of their stack frame. These
# entries pass both to the C++ routines as extra arguments, after the 7 `UpdateSubresource`
# arguments.
# At entry rsp+0x28/0x30/0x38 hold the source and the two pitches, and the caller's
# [rsp+0x50] / [rsp+0x70] is at entry rsp+0x58 / rsp+0x78.

    .globl uploadTrimmedEntry
uploadTrimmedEntry:
    sub rsp, 0x48
    mov rax, [rsp + 0x70]
    mov [rsp + 0x20], rax
    mov eax, [rsp + 0x78]
    mov [rsp + 0x28], rax
    mov eax, [rsp + 0x80]
    mov [rsp + 0x30], rax
    mov [rsp + 0x38], rbp
    call uploadTrimmed
    add rsp, 0x48
    ret

    .globl uploadSmallSingleEntry
uploadSmallSingleEntry:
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
    call uploadSmall
    add rsp, 0x58
    ret

    .globl uploadSmallLoopEntry
uploadSmallLoopEntry:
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
    call uploadSmall
    add rsp, 0x58
    ret

# The game's sound-slot release calls `criAtomExAcb_Release` with the slot at `rsi + r14`;
# `releaseSoundBank` needs the slot to read its type.

    .globl releaseSoundBankEntry
releaseSoundBankEntry:
    lea rdx, [rsi + r14]
    jmp releaseSoundBank
