/* Input sections GNU ld places first in libneverd's .text
   (--section-ordering-file, lib/sdk/CMakeLists.txt).  Every start runs the
   C++ initializers of LLVM's translation units, whose command-line options
   call templates of llvm::cl that each object instantiates and the linker
   keeps where the first instance landed, all over .text; the kernel maps
   64 KiB of code around each page a start touches.  Kept together right
   after the initializers, those templates cost a start under a megabyte of
   mapped code instead of about ten. */
.text : {
  *(.text.startup .text.startup.*)
  *(.text._ZN4llvm2cl* .text._ZNK4llvm2cl*)
}
