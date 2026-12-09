; The loader's assembly (x64 MASM): the thunks of replay.rs and after.rs,
; instruction for instruction as the Rust's global_asm! has them.
;
;   larp_replay_thunk   replay_win.cpp   a title function run again for the
;                                        added slots
;   larp_after_thunk    after_win.cpp    something of ours run right after a
;                                        call of the title's returns

EXTERN larp_replay_begin:PROC
EXTERN larp_replay_pass:PROC
EXTERN larp_replay_restore:PROC
EXTERN larp_replay_end:PROC
EXTERN larp_replay_tls_slot:QWORD
EXTERN larp_replay_flag_at:QWORD

EXTERN larp_after_enter:PROC
EXTERN larp_after_leave:PROC

PUBLIC larp_replay_thunk
PUBLIC larp_after_thunk

; One run of the function at [rbx] with the arguments the thunk saved.
RUN_ONCE MACRO
        lea     rsi, [rbp + 30h]
        lea     rdi, [rsp + 20h]
        mov     ecx, 8
        rep movsq
        mov     rcx, [rsp + 80h]
        mov     rdx, [rsp + 88h]
        mov     r8, [rsp + 90h]
        mov     r9, [rsp + 98h]
        mov     r10, [rsp + 0A0h]
        movaps  xmm0, xmmword ptr [rsp + 0B0h]
        movaps  xmm1, xmmword ptr [rsp + 0C0h]
        movaps  xmm2, xmmword ptr [rsp + 0D0h]
        movaps  xmm3, xmmword ptr [rsp + 0E0h]
        call    qword ptr [rbx]
ENDM

.code

; In: r11 = the function's Entry (what runs it as it was, at +0); everything
; else as the function's caller left it. rax and r11 carry nothing between
; functions in the title's calling convention.
larp_replay_thunk PROC FRAME
        mov     rax, gs:[58h]
        test    rax, rax
        jz      replay_as_it_was
        add     rax, larp_replay_tls_slot
        mov     rax, [rax]
        test    rax, rax
        jz      replay_as_it_was
        add     rax, larp_replay_flag_at
        cmp     byte ptr [rax], 0
        jne     replay_as_it_was
        jmp     replay_off_thread
replay_as_it_was:
        jmp     qword ptr [r11]
replay_off_thread:
        push    rbp
        .pushreg rbp
        mov     rbp, rsp
        .setframe rbp, 0
        push    rbx
        .pushreg rbx
        push    rsi
        .pushreg rsi
        push    rdi
        .pushreg rdi
        push    r12
        .pushreg r12
        sub     rsp, 100h
        .allocstack 100h
        .endprolog
        mov     [rsp + 80h], rcx
        mov     [rsp + 88h], rdx
        mov     [rsp + 90h], r8
        mov     [rsp + 98h], r9
        mov     [rsp + 0A0h], r10
        movaps  xmmword ptr [rsp + 0B0h], xmm0
        movaps  xmmword ptr [rsp + 0C0h], xmm1
        movaps  xmmword ptr [rsp + 0D0h], xmm2
        movaps  xmmword ptr [rsp + 0E0h], xmm3
        mov     rbx, r11
        mov     rcx, rbx
        call    larp_replay_begin
        mov     r12d, eax
replay_next:
        test    r12d, r12d
        jz      replay_last
        mov     rcx, rbx
        mov     edx, r12d
        call    larp_replay_pass
        RUN_ONCE
        dec     r12d
        jmp     replay_next
replay_last:
        mov     rcx, rbx
        call    larp_replay_restore
        RUN_ONCE
        mov     [rsp + 0A8h], rax
        movaps  xmmword ptr [rsp + 0F0h], xmm0
        mov     rcx, rbx
        call    larp_replay_end
        mov     rax, [rsp + 0A8h]
        movaps  xmm0, xmmword ptr [rsp + 0F0h]
        add     rsp, 100h
        pop     r12
        pop     rdi
        pop     rsi
        pop     rbx
        pop     rbp
        ret
larp_replay_thunk ENDP

; In: r11 = the site (from its stub); everything else as the title's call
; left it. Keeps the return address aside, puts its own second half in its
; place and jumps to the function the title called.
larp_after_thunk PROC
        push    rcx
        push    rdx
        push    r8
        push    r9
        sub     rsp, 68h
        movups  xmmword ptr [rsp + 20h], xmm0
        movups  xmmword ptr [rsp + 30h], xmm1
        movups  xmmword ptr [rsp + 40h], xmm2
        movups  xmmword ptr [rsp + 50h], xmm3
        mov     [rsp + 60h], r10
        mov     r8, rcx
        mov     rdx, [rsp + 88h]
        mov     rcx, r11
        call    larp_after_enter
        movups  xmm0, xmmword ptr [rsp + 20h]
        movups  xmm1, xmmword ptr [rsp + 30h]
        movups  xmm2, xmmword ptr [rsp + 40h]
        movups  xmm3, xmmword ptr [rsp + 50h]
        mov     r10, [rsp + 60h]
        add     rsp, 68h
        pop     r9
        pop     r8
        pop     rdx
        pop     rcx
        lea     r11, after_returned
        mov     [rsp], r11
        jmp     rax
after_returned:
        sub     rsp, 40h
        mov     [rsp + 20h], rax
        movups  xmmword ptr [rsp + 28h], xmm0
        call    larp_after_leave
        mov     r11, rax
        mov     rax, [rsp + 20h]
        movups  xmm0, xmmword ptr [rsp + 28h]
        add     rsp, 40h
        jmp     r11
larp_after_thunk ENDP

END
