# gcc's -pg code: mcount called past the frame setup -pg forces, and with
# -mfentry __fentry__ called first of all.  glibc's hooks keep every register
# an argument or a result can be in.  Both are imports here.
#   int add_scaled(int a, int b) { return a + 4 * b; }
#   long mix(long a, long b, long c, long d) { return (a ^ b) + c * d; }

        .intel_syntax noprefix
        .text

        .globl add_scaled
        .type add_scaled, @function
add_scaled:
        push rbp
        mov rbp, rsp
        call mcount
        lea eax, [rdi + rsi*4]
        pop rbp
        ret
        .size add_scaled, .-add_scaled

        .globl mix
        .type mix, @function
mix:
        call __fentry__
        xor rdi, rsi
        imul rdx, rcx
        lea rax, [rdi + rdx]
        ret
        .size mix, .-mix
