//===- PDBProcedureFrame.h - Where CodeView puts locals -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where the symbol records of a procedure put its variables, measured from
/// the stack pointer the procedure is entered with.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_PDBPROCEDUREFRAME_H
#define NEVERD_LIB_DEBUG_PDBPROCEDUREFRAME_H

#include "FrameVariables.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace pdb_loader_detail {

/// The register an unwind record of the image sets as a function's frame
/// register, and its value less the stack pointer at the entry.
struct FrameRegister {
  va_t Entry = 0;
  llvm::codeview::RegisterId Register = llvm::codeview::RegisterId::NONE;
  int64_t Displacement = 0;
};

/// Those of all functions of \p Image that have one, by their entries.
std::vector<FrameRegister> frameRegisters(const BinaryImage &Image);
/// The one of the function at \p Entry among \p Registers.
const FrameRegister *frameRegisterOf(llvm::ArrayRef<FrameRegister> Registers,
                                     va_t Entry);

/// A variable of a procedure and where in the frame its records put it.  The
/// variable's type is only an index until someone asks for it.
struct FrameLocal {
  std::optional<int64_t> Place;
  VariableSym Variable;
};

/// Reads the symbol records of one procedure, those of the calls inlined into
/// it among them: their variables take room in the same frame.
class ProcedureFrame {
public:
  /// \p Register is null where the unwind data name none.
  ProcedureFrame(llvm::codeview::CPUType CPU, const FrameRegister *Register)
      : CPU(CPU), Register(Register ? *Register : FrameRegister()) {}

  void read(const llvm::codeview::CVSymbol &Record);

  /// What the records read tell, each variable once at each of its places.
  std::vector<FrameLocal> locals() const;

private:
  /// What a record measures a place from.
  enum class Base : uint8_t {
    /// The register the procedure's frame record names for variables of the
    /// kind.
    OfFrame,
    /// A register where the record's range begins.
    OfRange,
    /// A register in the whole procedure, as the records do that debuggers
    /// from before ranges read.
    OfProcedure,
  };
  struct Placed {
    std::string Name;
    uint32_t Type = 0;
    /// A parameter of the procedure or of an inlined callee.
    bool IsParam = false;
    bool Inlined = false;
    Base From = Base::OfFrame;
    llvm::codeview::RegisterId Register = llvm::codeview::RegisterId::NONE;
    int64_t Offset = 0;
  };

  std::optional<int64_t> place(const Placed &Local) const;
  std::optional<int64_t> placeX86(const Placed &Local) const;
  void put(Base From, llvm::codeview::RegisterId Register, int64_t Offset);
  template <typename Symbol>
  static std::optional<Symbol> as(const llvm::codeview::CVSymbol &Record);

  const llvm::codeview::CPUType CPU;
  const FrameRegister Register;
  std::vector<Placed> Records;
  /// The variable the next ranges are of.
  std::optional<Placed> Current;
  unsigned InlineSites = 0;
  /// S_FRAMEPROC: the bytes the procedure takes for its frame and those of
  /// the registers it pushes beside, and what it addresses its variables by.
  bool FrameStated = false;
  uint32_t FrameBytes = 0;
  uint32_t SavedRegisterBytes = 0;
  /// The procedure takes room by run-time amounts, too.
  bool StackMoves = false;
  llvm::codeview::RegisterId LocalBase = llvm::codeview::RegisterId::NONE;
  llvm::codeview::RegisterId ParamBase = llvm::codeview::RegisterId::NONE;
  /// Whether ranges tell where the variables are.
  bool HasRanges = false;
};

} // namespace pdb_loader_detail
} // namespace neverd

#endif // NEVERD_LIB_DEBUG_PDBPROCEDUREFRAME_H
