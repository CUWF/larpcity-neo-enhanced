; The recording threads' routines (x64 MASM), instruction for instruction as
; the global_asm! of the Rust front end's subrender.rs has them.
;
; One routine for each of the six instructions of the title that address a
; state record's pointers by the queue slot, called in its place: the
; instruction itself for a slot below five, else the same on the cell
; larp_subrender_track_cell_c gives. larp_track_cell takes the record, the
; slot and the kind on the stack, returns the cell in rax and keeps every
; other register and the flags; the two that clear keep the flags themselves,
; the others stand before a `test` or a `cmp`. The two shadow-view routines
; likewise: the title's load for one of its five threads, else the view
; larp_subrender_shadow_view_c gives.

EXTERN larp_subrender_track_cell_c:PROC
EXTERN larp_subrender_shadow_view_c:PROC

PUBLIC larp_shadow_view_r12
PUBLIC larp_shadow_view_r15
PUBLIC larp_track_load_first
PUBLIC larp_track_store_first
PUBLIC larp_track_clear_second
PUBLIC larp_track_load_second
PUBLIC larp_track_store_second
PUBLIC larp_track_clear_first

; Saves what a C function may change, calls `callee` with the three values
; the caller pushed, restores; the result stays in rax.
CALL_KEEPING MACRO callee
        pushfq
        push    rbp
        mov     rbp, rsp
        push    rcx
        push    rdx
        push    r8
        push    r9
        push    r10
        push    r11
        lea     rsp, [rsp - 80h]
        and     rsp, -16
        movups  xmmword ptr [rsp + 20h], xmm0
        movups  xmmword ptr [rsp + 30h], xmm1
        movups  xmmword ptr [rsp + 40h], xmm2
        movups  xmmword ptr [rsp + 50h], xmm3
        movups  xmmword ptr [rsp + 60h], xmm4
        movups  xmmword ptr [rsp + 70h], xmm5
        mov     rcx, [rbp + 40]
        mov     rdx, [rbp + 32]
        mov     r8, [rbp + 24]
        call    callee
        movups  xmm0, xmmword ptr [rsp + 20h]
        movups  xmm1, xmmword ptr [rsp + 30h]
        movups  xmm2, xmmword ptr [rsp + 40h]
        movups  xmm3, xmmword ptr [rsp + 50h]
        movups  xmm4, xmmword ptr [rsp + 60h]
        movups  xmm5, xmmword ptr [rsp + 70h]
        lea     rsp, [rbp - 48]
        pop     r11
        pop     r10
        pop     r9
        pop     r8
        pop     rdx
        pop     rcx
        pop     rbp
        popfq
        ret
ENDM

.code

larp_track_cell PROC
        CALL_KEEPING larp_subrender_track_cell_c
larp_track_cell ENDP

larp_shadow_view PROC
        CALL_KEEPING larp_subrender_shadow_view_c
larp_shadow_view ENDP

larp_shadow_view_r12 PROC
        pushfq
        cmp     eax, 80
        jae     added
        mov     rax, [rax + rdx]
        mov     r12, [rax + rcx*8]
        popfq
        ret
added:  push    rdx
        push    rax
        push    rcx
        call    larp_shadow_view
        lea     rsp, [rsp + 24]
        mov     r12, rax
        popfq
        ret
larp_shadow_view_r12 ENDP

larp_shadow_view_r15 PROC
        pushfq
        cmp     eax, 80
        jae     added
        mov     rax, [rax + rdx]
        mov     r15, [rax + rcx*8]
        popfq
        ret
added:  push    rdx
        push    rax
        push    rcx
        call    larp_shadow_view
        lea     rsp, [rsp + 24]
        mov     r15, rax
        popfq
        ret
larp_shadow_view_r15 ENDP

larp_track_load_first PROC
        cmp     edi, 5
        jae     added
        mov     r12, [r13 + rdi*8]
        ret
added:  push    rax
        push    r13
        push    rdi
        push    0
        call    larp_track_cell
        lea     rsp, [rsp + 24]
        mov     r12, [rax]
        pop     rax
        ret
larp_track_load_first ENDP

larp_track_store_first PROC
        cmp     edi, 5
        jae     added
        mov     [r13 + rdi*8], r12
        ret
added:  push    rax
        push    r13
        push    rdi
        push    0
        call    larp_track_cell
        lea     rsp, [rsp + 24]
        mov     [rax], r12
        pop     rax
        ret
larp_track_store_first ENDP

larp_track_clear_second PROC
        pushfq
        cmp     edi, 5
        jae     added
        mov     qword ptr [r13 + rdi*8 + 28h], 0
        popfq
        ret
added:  push    rax
        push    r13
        push    rdi
        push    1
        call    larp_track_cell
        lea     rsp, [rsp + 24]
        mov     qword ptr [rax], 0
        pop     rax
        popfq
        ret
larp_track_clear_second ENDP

larp_track_load_second PROC
        cmp     r12d, 5
        jae     added
        mov     rbx, [r14 + r12*8 + 28h]
        ret
added:  push    rax
        push    r14
        push    r12
        push    1
        call    larp_track_cell
        lea     rsp, [rsp + 24]
        mov     rbx, [rax]
        pop     rax
        ret
larp_track_load_second ENDP

larp_track_store_second PROC
        cmp     r12d, 5
        jae     added
        mov     [r14 + r12*8 + 28h], rbx
        ret
added:  push    rax
        push    r14
        push    r12
        push    1
        call    larp_track_cell
        lea     rsp, [rsp + 24]
        mov     [rax], rbx
        pop     rax
        ret
larp_track_store_second ENDP

larp_track_clear_first PROC
        pushfq
        cmp     r12d, 5
        jae     added
        mov     qword ptr [r14 + r12*8], 0
        popfq
        ret
added:  push    rax
        push    r14
        push    r12
        push    0
        call    larp_track_cell
        lea     rsp, [rsp + 24]
        mov     qword ptr [rax], 0
        pop     rax
        popfq
        ret
larp_track_clear_first ENDP

END
