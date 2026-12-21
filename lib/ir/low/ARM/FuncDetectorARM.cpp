//===- FuncDetectorARM.cpp - ARM32 function-entry scanning ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// ARM32 (ARM and Thumb) direct-call discovery.  Thumb BL is two halfwords
/// and ARM/Thumb interworking can change the decoder state, so this walk
/// uses the architecture decoder rather than a fixed-width mask.
///
//===----------------------------------------------------------------------===//

#include "../FuncDetectorDetail.h"

#include "neverd/lift/ARM/ARMLifter.h"
#include "neverd/lift/ARM/ARMRegs.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <capstone/arm.h>

namespace neverd {
namespace func_detect_detail {

void scanSegmentCallsARM(const BinaryImage &Img, Decoder &Dec,
                         const Segment *Seg, va_t Start, va_t End,
                         std::set<va_t> &Out, const Cancellation *Control) {
  va_t Cur = Start;
  while (Cur < End) {
    func_detect_detail::checkCancellation(Control);
    size_t Off = static_cast<size_t>(Cur - Seg->VA);
    if (Off >= Seg->Data.size())
      break;
    if (!Dec.selectMode(Img, Cur)) {
      ++Cur;
      continue;
    }
    DecodedInsn DI;
    const size_t Remain =
        static_cast<size_t>(std::min<va_t>(Seg->Data.size() - Off, End - Cur));
    int Sz = Dec.decodeOne(Seg->Data.data() + Off, Remain, Cur, DI);
    if (Sz == 0) {
      Cur++;
      continue;
    }
    if (!Img.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Sz)) ||
        Img.instructionModeAt(Cur + Sz - 1) != Dec.currentMode()) {
      Cur += Sz;
      continue;
    }
    va_t Tgt = Dec.directCallTarget(DI);
    if (Tgt != InvalidVA && Img.hasExecutableCodeOwnerAt(Tgt))
      Out.insert(Tgt);
    Cur += Sz;
  }
}

void findARMTailJumpTargets(const BinaryImage &Img, Decoder &Dec,
                            const std::set<va_t> &Entries, std::set<va_t> &Out,
                            const Cancellation *Control) {
  const bool PreviousDetail = Dec.detailEnabled();
  Dec.setDetail(true);
  std::set<va_t> Known = Entries;
  // The starts whose code is still to be read, or to be read again because
  // a start found since bounds the routine sooner.
  std::vector<va_t> Work(Entries.rbegin(), Entries.rend());
  std::set<va_t> Queued = Entries;
  llvm::DenseSet<va_t> Visited;
  std::set<va_t> Pending;
  llvm::SmallVector<va_t, 8> Leaving;
  while (!Work.empty()) {
    func_detect_detail::checkCancellation(Control);
    const va_t Start = Work.back();
    Work.pop_back();
    Queued.erase(Start);
    const Segment *Seg = Img.getSegmentFor(Start);
    if (!Seg || !Seg->isExecutable())
      continue;
    // A routine is one run of code: it ends no later than where the next
    // routine known starts. Its instructions are read from its start along
    // its own branches, so the data it keeps among them is never read as
    // an instruction: a word of data is a jump as often as anything else.
    const auto Next = Known.upper_bound(Start);
    const va_t Limit = std::min<va_t>(Next == Known.end() ? InvalidVA : *Next,
                                      Seg->VA + Seg->Data.size());
    Visited.clear();
    Pending.clear();
    Leaving.clear();
    Pending.insert(Start);
    while (!Pending.empty()) {
      va_t Cur = *Pending.begin();
      Pending.erase(Pending.begin());
      while (Cur >= Start && Cur < Limit && Visited.insert(Cur).second) {
        func_detect_detail::checkCancellation(Control);
        const size_t Off = static_cast<size_t>(Cur - Seg->VA);
        if (!Dec.selectMode(Img, Cur))
          break;
        DecodedInsn DI;
        const int Sz = Dec.decodeOne(Seg->Data.data() + Off,
                                     Seg->Data.size() - Off, Cur, DI);
        if (Sz <= 0 || !DI.Raw || !DI.Raw->detail ||
            !Img.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Sz)) ||
            Img.instructionModeAt(Cur + Sz - 1) != Dec.currentMode())
          break;
        const ARMLifter::ControlInfo Kind =
            ARMLifter::classifyControl(DI.Raw, Dec.currentMode());
        if (Kind.Kind == ARMLifter::ControlKind::None ||
            Kind.Kind == ARMLifter::ControlKind::DirectCall ||
            Kind.Kind == ARMLifter::ControlKind::IndirectCall) {
          Cur += static_cast<va_t>(Sz);
          continue;
        }
        const cs_arm &Arm = DI.Raw->detail->arm;
        if (Kind.Kind == ARMLifter::ControlKind::DirectBranch &&
            Kind.TargetMode == LowInstructionTargetMode::Preserve) {
          // The target is the last immediate: a compare-and-branch names
          // the register it tests first.
          va_t Target = InvalidVA;
          for (uint8_t Index = Arm.op_count; Index-- > 0;)
            if (Arm.operands[Index].type == ARM_OP_IMM) {
              Target = static_cast<va_t>(Arm.operands[Index].imm);
              break;
            }
          if (Target != InvalidVA) {
            if (Target >= Start && Target < Limit)
              Pending.insert(Target);
            else if (!Kind.IsConditional)
              Leaving.push_back(Target);
          }
        }
        // Past a conditional transfer the code goes on; past any other it
        // goes on only where a branch of the routine leads.
        if (!Kind.IsConditional)
          break;
        Cur += static_cast<va_t>(Sz);
      }
    }
    for (va_t Target : Leaving) {
      if (Known.count(Target) || !Img.hasExecutableCodeOwnerAt(Target) ||
          Img.instructionModeAt(Target) != Img.instructionModeAt(Start))
        continue;
      // Where it goes is a routine of its own. It may bound sooner the
      // routine read before it, whose jumps past it then leave that one.
      const auto After = Known.upper_bound(Target);
      if (After != Known.begin() && Queued.insert(*std::prev(After)).second)
        Work.push_back(*std::prev(After));
      Known.insert(Target);
      Out.insert(Target);
      if (Queued.insert(Target).second)
        Work.push_back(Target);
    }
  }
  Dec.setDetail(PreviousDetail);
}

} // namespace func_detect_detail
} // namespace neverd
