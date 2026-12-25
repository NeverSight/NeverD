// GCC 15.2 `gcc -O2 -fno-pic -fcf-protection=none -S` of a switch whose first case
// aborts, which GCC moves to the cold part. The table alone enters the part,
// and holds the address of each case:
//   extern void abort(void);
//   extern long cold_case_take(long, long);
//   long cold_case_pick(unsigned kind, long a, long b) {
//     switch (kind) {
//     case 0: abort();
//     case 1: return cold_case_take(a, b) + b;
//     case 2: return cold_case_take(b, a) * a;
//     case 3: return cold_case_take(a + b, a) - b;
//     case 4: return cold_case_take(a, a) ^ b;
//     case 5: return cold_case_take(b, b) + a * 3;
//     default: return cold_case_take(a - b, 1) + a + b;
//     }
//   }
	.text
	.section	.text.unlikely,"ax",@progbits
	.text
	.globl	cold_case_pick
	.type	cold_case_pick, @function
cold_case_pick:
	.cfi_startproc
	subq	$24, %rsp
	.cfi_def_cfa_offset 32
	movq	%rsi, %rcx
	cmpl	$5, %edi
	ja	.L2
	movl	%edi, %edi
	jmp	*.L4(,%rdi,8)
	.section	.rodata
	.align 8
	.align 4
.L4:
	.quad	.L9
	.quad	.L8
	.quad	.L7
	.quad	.L6
	.quad	.L5
	.quad	.L3
	.text
.L5:
	movq	%rsi, %rdi
	movq	%rdx, (%rsp)
	call	cold_case_take
	xorq	(%rsp), %rax
	addq	$24, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 8
	ret
.L3:
	.cfi_restore_state
	movq	%rsi, (%rsp)
	movq	%rdx, %rdi
	movq	%rdx, %rsi
	call	cold_case_take
	movq	(%rsp), %rcx
	addq	$24, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 8
	movq	%rax, %rdx
	leaq	(%rcx,%rcx,2), %rax
	addq	%rdx, %rax
	ret
.L8:
	.cfi_restore_state
	movq	%rdx, %rsi
	movq	%rcx, %rdi
	movq	%rdx, (%rsp)
	call	cold_case_take
	addq	(%rsp), %rax
	addq	$24, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 8
	ret
.L7:
	.cfi_restore_state
	movq	%rdx, %rdi
	movq	%rsi, (%rsp)
	call	cold_case_take
	imulq	(%rsp), %rax
	addq	$24, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 8
	ret
.L6:
	.cfi_restore_state
	leaq	(%rdx,%rsi), %rdi
	movq	%rdx, (%rsp)
	call	cold_case_take
	subq	(%rsp), %rax
	addq	$24, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 8
	ret
.L2:
	.cfi_restore_state
	movq	%rsi, %rdi
	movq	%rsi, 8(%rsp)
	movl	$1, %esi
	subq	%rdx, %rdi
	movq	%rdx, (%rsp)
	call	cold_case_take
	addq	8(%rsp), %rax
	addq	(%rsp), %rax
	addq	$24, %rsp
	.cfi_def_cfa_offset 8
	ret
	.cfi_endproc
	.section	.text.unlikely
	.cfi_startproc
	.type	cold_case_pick.cold, @function
cold_case_pick.cold:
.LFSB0:
.L9:
	.cfi_def_cfa_offset 32
	call	abort
	.cfi_endproc
	.text
	.size	cold_case_pick, .-cold_case_pick
	.section	.text.unlikely
	.size	cold_case_pick.cold, .-cold_case_pick.cold
	.text
