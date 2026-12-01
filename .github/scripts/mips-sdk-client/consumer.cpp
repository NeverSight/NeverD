#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Disassembler.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>

#include <cstdio>
#include <cstring>
#include <vector>

static int error(char *detail) {
  if (detail) {
    std::fprintf(stderr, "%s\n", detail);
    LLVMDisposeMessage(detail);
  }
  return 1;
}

int main(int argc, char **argv) {
  if (argc != 7)
    return 2;
  const char *action = argv[1], *triple = argv[2], *cpu = argv[3], *abi = argv[4];
  LLVMInitializeMipsTargetInfo();
  LLVMInitializeMipsTarget();
  LLVMInitializeMipsTargetMC();
  LLVMInitializeMipsAsmPrinter();
  LLVMInitializeMipsAsmParser();
  LLVMInitializeMipsDisassembler();
  char *message = nullptr;
  LLVMMemoryBufferRef buffer = nullptr;
  if (LLVMCreateMemoryBufferWithContentsOfFile(argv[5], &buffer, &message))
    return error(message);
  if (std::strcmp(action, "decode") == 0) {
    LLVMDisasmContextRef dc =
        LLVMCreateDisasmCPUFeatures(triple, cpu, "+noabicalls", nullptr, 0, nullptr, nullptr);
    if (!dc)
      return 1;
    const char *start = LLVMGetBufferStart(buffer);
    std::vector<uint8_t> bytes(start, start + LLVMGetBufferSize(buffer));
    FILE *output = std::fopen(argv[6], "w");
    if (!output)
      return 1;
    for (size_t pos = 0; pos < bytes.size();) {
      char text[256];
      const size_t len = LLVMDisasmInstruction(dc, bytes.data() + pos, bytes.size() - pos,
                                               pos, text, sizeof(text));
      if (!len)
        return 1;
      std::fprintf(output, "%zu %zu %s\n", pos, len, text);
      pos += len;
    }
    LLVMDisposeMemoryBuffer(buffer);
    LLVMDisasmDispose(dc);
    return std::fclose(output) != 0;
  }
  if (std::strcmp(action, "emit") != 0)
    return 2;
  LLVMTargetRef target = nullptr;
  if (LLVMGetTargetFromTriple(triple, &target, &message))
    return error(message);
  LLVMTargetMachineOptionsRef options = LLVMCreateTargetMachineOptions();
  LLVMTargetMachineOptionsSetCPU(options, cpu);
  LLVMTargetMachineOptionsSetABI(options, abi);
  LLVMTargetMachineOptionsSetFeatures(options, "+noabicalls");
  LLVMTargetMachineOptionsSetRelocMode(options, LLVMRelocStatic);
  LLVMTargetMachineOptionsSetCodeGenOptLevel(options, LLVMCodeGenLevelDefault);
  LLVMTargetMachineRef machine = LLVMCreateTargetMachineWithOptions(target, triple, options);
  LLVMDisposeTargetMachineOptions(options);
  if (!machine)
    return 1;
  LLVMContextRef context = LLVMContextCreate();
  LLVMModuleRef module = nullptr;
  if (LLVMParseIRInContext2(context, buffer, &module, &message))
    return error(message);
  LLVMDisposeMemoryBuffer(buffer);
  LLVMSetTarget(module, triple);
  LLVMTargetDataRef layout = LLVMCreateTargetDataLayout(machine);
  LLVMSetModuleDataLayout(module, layout);
  LLVMDisposeTargetData(layout);
  if (LLVMVerifyModule(module, LLVMReturnStatusAction, &message))
    return error(message);
  LLVMDisposeMessage(message);
  message = nullptr;
  if (LLVMTargetMachineEmitToFile(machine, module, argv[6], LLVMObjectFile, &message))
    return error(message);
  LLVMDisposeModule(module);
  LLVMContextDispose(context);
  LLVMDisposeTargetMachine(machine);
  return 0;
}
