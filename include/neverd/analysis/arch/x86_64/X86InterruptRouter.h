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
  llvm::Expected<std::optional<uint64_t>> readMSR(uint32_t CPU,
                                                  uint32_t Index) const;
  llvm::Error writeICR(uint32_t Sender, uint64_t Command);
  /// Model a chipset which arbitrates by TPR class and rotates among tied CPUs.
  void bindTaskPriorityArbitration() { TaskPriorityArbitration = true; }

  /// Write an owned guest MSR. False requests #GP(0). An error identifies
  /// an operation for which the platform has no delivery model.
  llvm::Expected<bool> writeMSR(uint32_t Sender, uint32_t Index,
                                uint64_t Value);

  /// A compatibility-format physical MSI or an already translated device
  /// message from the platform's interrupt remapper.
  llvm::Error writeMSI(uint64_t Address, uint32_t Data);
  llvm::Error deliverRemappedMSI(uint32_t Destination, bool Logical,
                                 bool LowestPriority, uint8_t Vector);

  enum class Delivery : uint8_t { Fixed, Lowest, SMI, NMI = 4, INIT, SIPI };
  struct Redirection {
    uint32_t Destination;
    uint8_t Vector = 0;
    Delivery Mode = Delivery::Fixed;
    bool Logical = false, Level = false, Masked = false;
  };
  /// A fixed physical pin or a route with its x2APIC destination resolved by
  /// the interrupt remapper. Asserted is the level after polarity conversion.
  llvm::Error bindPin(unsigned Pin, uint8_t Destination, uint8_t Vector,
                      bool LevelTriggered, bool Masked);
  llvm::Error bindPin(unsigned Pin, Redirection Route);
  llvm::Error setPinAsserted(unsigned Pin, bool Asserted);
  llvm::Error setPinMasked(unsigned Pin, bool Masked);
  llvm::Expected<std::optional<translate::X86LocalApicEOI>>
  endOfInterrupt(uint32_t CPU);
  void ioApicEOI(uint8_t Vector);

  static constexpr uint32_t IDMsr = 0x802, TPRMsr = 0x808, PPRMsr = 0x80a,
                            EOIMsr = 0x80b, LDRMsr = 0x80d, ICRMsr = 0x830,
                            SelfIPIMsr = 0x83f;
  static constexpr bool ownsMSR(uint32_t Index) {
    return Index == IDMsr || Index == TPRMsr || Index == PPRMsr ||
           Index == EOIMsr || Index == LDRMsr ||
           (Index >= 0x810 && Index <= 0x827) || Index == ICRMsr ||
           Index == SelfIPIMsr;
  }

private:
  struct Processor {
    X86ModeInterrupts Inputs;
    uint64_t ICR = 0;
  };
  struct Pin {
    Redirection Route;
    bool Asserted = false, RemoteIRR = false;
  };
  std::map<uint32_t, Processor> CPUs;
  std::map<unsigned, Pin> Pins;
  bool TaskPriorityArbitration = false;
  std::optional<uint32_t> LastLowest;
  llvm::Error deliverLowest(llvm::ArrayRef<uint32_t> Candidates, uint8_t Vector,
                            bool Level, bool Asserted);
  void servicePin(Pin &P);
};

} // namespace neverd::analysis

#endif // NEVERD_ANALYSIS_ARCH_X86_64_X86INTERRUPTROUTER_H
