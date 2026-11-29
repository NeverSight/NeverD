//===- X86InterruptRouter.h - x86 IPI and device delivery ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Serialized interrupt producers for enabled x2APIC logical processors.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_ANALYSIS_ARCH_X86_64_X86INTERRUPTROUTER_H
#define NEVERD_ANALYSIS_ARCH_X86_64_X86INTERRUPTROUTER_H

#include "neverd/analysis/arch/x86_64/X86ModeExecution.h"

#include <map>

namespace neverd::analysis {

class X86InterruptRouter {
public:
  /// Each processor has a stable bank used directly by X86ModeExecution::run.
  llvm::Error addProcessor(uint32_t ID, X86ModeInterrupts Initial);
  llvm::Expected<X86ModeInterrupts &> inputs(uint32_t ID);
  llvm::Expected<uint64_t> readICR(uint32_t Sender) const;
  llvm::Error writeICR(uint32_t Sender, uint64_t Command);

  /// Write an owned guest MSR. False requests #GP(0). An error identifies
  /// an operation for which the platform has no delivery model.
  llvm::Expected<bool> writeMSR(uint32_t Sender, uint32_t Index,
                                uint64_t Value);

  /// A PCI compatibility-format, physical-destination, fixed edge MSI.
  llvm::Error writeMSI(uint64_t Address, uint32_t Data);

  /// One fixed physical I/O APIC redirection entry. The caller supplies
  /// the logical level after applying the pin's configured polarity.
  llvm::Error bindPin(unsigned Pin, uint8_t Destination, uint8_t Vector,
                      bool LevelTriggered, bool Masked);
  llvm::Error setPinAsserted(unsigned Pin, bool Asserted);
  llvm::Error setPinMasked(unsigned Pin, bool Masked);
  llvm::Expected<std::optional<translate::X86LocalApicEOI>>
  endOfInterrupt(uint32_t CPU);
  void ioApicEOI(uint8_t Vector);

  static constexpr uint32_t EOIMsr = 0x80b, ICRMsr = 0x830, SelfIPIMsr = 0x83f;
  static constexpr bool ownsMSR(uint32_t Index) {
    return Index == EOIMsr || Index == ICRMsr || Index == SelfIPIMsr;
  }

private:
  struct Processor {
    X86ModeInterrupts Inputs;
    uint64_t ICR = 0;
  };
  struct Pin {
    uint8_t Destination, Vector;
    bool Level, Masked, Asserted = false, RemoteIRR = false;
  };
  std::map<uint32_t, Processor> CPUs;
  std::map<unsigned, Pin> Pins;
  void servicePin(Pin &P);
};

} // namespace neverd::analysis

#endif // NEVERD_ANALYSIS_ARCH_X86_64_X86INTERRUPTROUTER_H
