// GCC 15.2 `gcc -O2 -fPIC -fcf-protection=none -S` of a switch whose first case
// aborts, which GCC moves to the cold part. The table alone enters the part,
// and holds the distance from the table to each case:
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
	pushq	%rbx
	.cfi_def_cfa_offset 16
	.cfi_offset 3, -16
	movq	%rsi, %rcx
	movq	%rdx, %rbx
	subq	$16, %rsp
	.cfi_def_cfa_offset 32
	cmpl	$5, %edi
	ja	.L2
	leaq	.L4(%rip), %rdx
	movl	%edi, %edi
	movslq	(%rdx,%rdi,4), %rax
	addq	%rdx, %rax
	jmp	*%rax
	.section	.rodata
	.align 4
	.align 4
.L4:
	.long	.L9-.L4
	.long	.L8-.L4
	.long	.L7-.L4
	.long	.L6-.L4
	.long	.L5-.L4
	.long	.L3-.L4
	.text
.L5:
	movq	%rsi, %rdi
	call	cold_case_take@PLT
	addq	$16, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 16
	xorq	%rbx, %rax
	popq	%rbx
	.cfi_def_cfa_offset 8
	ret
.L3:
	.cfi_restore_state
	movq	%rsi, 8(%rsp)
	movq	%rbx, %rdi
	movq	%rbx, %rsi
	call	cold_case_take@PLT
	movq	8(%rsp), %rcx
	addq	$16, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 16
	movq	%rax, %rdx
	popq	%rbx
	.cfi_def_cfa_offset 8
	leaq	(%rcx,%rcx,2), %rax
	addq	%rdx, %rax
	ret
.L8:
	.cfi_restore_state
	movq	%rbx, %rsi
	movq	%rcx, %rdi
	call	cold_case_take@PLT
	addq	$16, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 16
	addq	%rbx, %rax
	popq	%rbx
	.cfi_def_cfa_offset 8
	ret
.L7:
	.cfi_restore_state
	movq	%rbx, %rdi
	movq	%rsi, 8(%rsp)
	call	cold_case_take@PLT
	imulq	8(%rsp), %rax
	addq	$16, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 16
	popq	%rbx
	.cfi_def_cfa_offset 8
	ret
.L6:
	.cfi_restore_state
	leaq	(%rbx,%rsi), %rdi
	call	cold_case_take@PLT
	addq	$16, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 16
	subq	%rbx, %rax
	popq	%rbx
	.cfi_def_cfa_offset 8
	ret
.L2:
	.cfi_restore_state
	movq	%rsi, %rdi
	movq	%rsi, 8(%rsp)
	movl	$1, %esi
	subq	%rdx, %rdi
	call	cold_case_take@PLT
	addq	8(%rsp), %rax
	addq	$16, %rsp
	.cfi_def_cfa_offset 16
	addq	%rbx, %rax
	popq	%rbx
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
	.cfi_offset 3, -16
	call	abort@PLT
	.cfi_endproc
	.text
	.size	cold_case_pick, .-cold_case_pick
	.section	.text.unlikely
	.size	cold_case_pick.cold, .-cold_case_pick.cold
	.text
