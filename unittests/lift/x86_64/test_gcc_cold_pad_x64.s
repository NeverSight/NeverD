// GCC 15.2 `g++ -std=c++17 -O2 -fPIC -S` of
//   extern "C" int step(int at);
//   extern "C" void leave(int id) noexcept;
//   struct Guard {
//     int id;
//     ~Guard() { leave(id); }
//   };
//   extern "C" int gcc_cold_pad(int first) {
//     Guard guard{first};
//     int sum = step(first);
//     try {
//       sum += step(first + 1);
//     } catch (...) {
//       sum ^= step(first + 2);
//     }
//     return sum;
//   }
// The handler lies in `gcc_cold_pad.cold`, whose first code is the landing pad
// of the handler's end.  A pad at offset zero of its table's base would read as
// none, so a `nop` comes first, and the CFA and saved-register rules of the
// part's FDE take effect after it.
	.text
	.section	.text.unlikely,"ax",@progbits
.LCOLDB0:
	.text
.LHOTB0:
	.p2align 4
	.globl	gcc_cold_pad
	.type	gcc_cold_pad, @function
gcc_cold_pad:
.LFB3:
	.cfi_startproc
	.cfi_personality 0x9b,DW.ref.__gxx_personality_v0
	.cfi_lsda 0x1b,.LLSDA3
	endbr64
	pushq	%rbp
	.cfi_def_cfa_offset 16
	.cfi_offset 6, -16
	pushq	%rbx
	.cfi_def_cfa_offset 24
	.cfi_offset 3, -24
	movl	%edi, %ebx
	subq	$8, %rsp
	.cfi_def_cfa_offset 32
.LEHB0:
	call	step@PLT
.LEHE0:
	leal	1(%rbx), %edi
	movl	%eax, %ebp
.LEHB1:
	call	step@PLT
.LEHE1:
	addl	%eax, %ebp
.L3:
	movl	%ebx, %edi
	call	leave@PLT
	addq	$8, %rsp
	.cfi_remember_state
	.cfi_def_cfa_offset 24
	movl	%ebp, %eax
	popq	%rbx
	.cfi_def_cfa_offset 16
	popq	%rbp
	.cfi_def_cfa_offset 8
	ret
.L9:
	.cfi_restore_state
	endbr64
	jmp	.L10
.L7:
	endbr64
	jmp	.L2
	.section	.gcc_except_table,"a",@progbits
	.align 4
.LLSDA3:
	.byte	0xff
	.byte	0x9b
	.uleb128 .LLSDATT3-.LLSDATTD3
.LLSDATTD3:
	.byte	0x1
	.uleb128 .LLSDACSE3-.LLSDACSB3
.LLSDACSB3:
	.uleb128 .LEHB0-.LFB3
	.uleb128 .LEHE0-.LEHB0
	.uleb128 .L9-.LFB3
	.uleb128 0
	.uleb128 .LEHB1-.LFB3
	.uleb128 .LEHE1-.LEHB1
	.uleb128 .L7-.LFB3
	.uleb128 0x1
.LLSDACSE3:
	.byte	0x1
	.byte	0
	.align 4
	.long	0

.LLSDATT3:
	.text
	.cfi_endproc
	.section	.text.unlikely
	.cfi_startproc
	.cfi_personality 0x9b,DW.ref.__gxx_personality_v0
	.cfi_lsda 0x1b,.LLSDAC3
	.type	gcc_cold_pad.cold, @function
gcc_cold_pad.cold:
.LFSB3:
	nop
.L6:
	.cfi_def_cfa_offset 32
	.cfi_offset 3, -24
	.cfi_offset 6, -16
	endbr64
.L10:
	movq	%rax, %rbp
.L5:
	movl	%ebx, %edi
	call	leave@PLT
	movq	%rbp, %rdi
.LEHB2:
	call	_Unwind_Resume@PLT
.LEHE2:
.L2:
	movq	%rax, %rdi
	call	__cxa_begin_catch@PLT
	leal	2(%rbx), %edi
.LEHB3:
	call	step@PLT
.LEHE3:
	xorl	%eax, %ebp
.LEHB4:
	call	__cxa_end_catch@PLT
.LEHE4:
	jmp	.L3
.L8:
	endbr64
	movq	%rax, %rbp
	call	__cxa_end_catch@PLT
	jmp	.L5
	.cfi_endproc
.LFE3:
	.section	.gcc_except_table
	.align 4
.LLSDAC3:
	.byte	0xff
	.byte	0x9b
	.uleb128 .LLSDATTC3-.LLSDATTDC3
.LLSDATTDC3:
	.byte	0x1
	.uleb128 .LLSDACSEC3-.LLSDACSBC3
.LLSDACSBC3:
	.uleb128 .LEHB2-.LCOLDB0
	.uleb128 .LEHE2-.LEHB2
	.uleb128 0
	.uleb128 0
	.uleb128 .LEHB3-.LCOLDB0
	.uleb128 .LEHE3-.LEHB3
	.uleb128 .L8-.LCOLDB0
	.uleb128 0
	.uleb128 .LEHB4-.LCOLDB0
	.uleb128 .LEHE4-.LEHB4
	.uleb128 .L6-.LCOLDB0
	.uleb128 0
.LLSDACSEC3:
	.byte	0x1
	.byte	0
	.align 4
	.long	0

.LLSDATTC3:
	.section	.text.unlikely
	.text
	.size	gcc_cold_pad, .-gcc_cold_pad
	.section	.text.unlikely
	.size	gcc_cold_pad.cold, .-gcc_cold_pad.cold
.LCOLDE0:
	.text
.LHOTE0:
	.hidden	DW.ref.__gxx_personality_v0
	.weak	DW.ref.__gxx_personality_v0
	.section	.data.rel.local.DW.ref.__gxx_personality_v0,"awG",@progbits,DW.ref.__gxx_personality_v0,comdat
	.align 8
	.type	DW.ref.__gxx_personality_v0, @object
	.size	DW.ref.__gxx_personality_v0, 8
DW.ref.__gxx_personality_v0:
	.quad	__gxx_personality_v0
	.globl	__gxx_personality_v0
	.section	.note.GNU-stack,"",@progbits
	.section	.note.gnu.property,"a"
	.align 8
	.long	1f - 0f
	.long	4f - 1f
	.long	5
0:
	.string	"GNU"
1:
	.align 8
	.long	0xc0000002
	.long	3f - 2f
2:
	.long	0x3
3:
	.align 8
4:
