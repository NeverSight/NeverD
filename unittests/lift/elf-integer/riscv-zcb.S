// a0 points to XLEN-sized output slots. The first slot also exercises partial stores.
#if __riscv_xlen == 64
#define LOAD ld
#define STORE sd
#else
#define LOAD lw
#define STORE sw
#endif
.text
.globl eval
.type eval,@function
eval:
 .set offset,__riscv_xlen/8
 .macro save
 STORE a3,offset(a0)
 .set offset,offset+__riscv_xlen/8
 .endm
 STORE a1,0(a0)
 .irp index,0,1,2,3
 c.lbu a3,\index(a0)
 save
 .endr
 .irp op,c.lhu,c.lh
 .irp index,0,2
 \op a3,\index(a0)
 save
 .endr
 .endr
 mv a4,a2
 .irp index,0,1,2,3
 c.sb a4,\index(a0)
 LOAD a3,0(a0)
 save
 srli a4,a4,8
 .endr
 .irp index,0,2
 c.sh a1,\index(a0)
 LOAD a3,0(a0)
 save
 .endr
 .macro unary op
 mv a3,a1
 \op a3
 save
 .endm
 unary c.zext.b
 unary c.sext.b
 unary c.zext.h
 unary c.sext.h
#if __riscv_xlen == 64
 unary c.zext.w
#endif
 unary c.not
 mv a3,a1
 c.mul a3,a2
 save
 mv a3,a1
 c.mul a3,a3
 save
 mv a0,a1
 ret
.size eval,.-eval
