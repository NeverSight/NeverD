//===- DWARFReaderPool.cpp - Reading DIEs from several threads ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DWARFReaderPool.h"

#include "DWARFContexts.h"

#include "neverd/debug/Limits.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/DebugInfo/DWARF/DWARFDie.h"
#include "llvm/DebugInfo/DWARF/DWARFUnit.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Error.h"

#include <algorithm>

namespace neverd {

struct DWARFReaderPool::Reader {
  /// Outlives Context, which resolves a relocatable object's relocations
  /// through it whenever it reads a value.
  std::unique_ptr<llvm::object::ObjectFile> Object;
  std::unique_ptr<llvm::DWARFContext> Context;
  /// The units whose DIEs Context keeps, by offset, and their length.
  llvm::DenseSet<uint64_t> Units;
  uint64_t UnitBytes = 0;

  bool holdsUnitOf(uint64_t Offset) {
    const llvm::DWARFUnit *Unit =
        Context ? Context->getUnitForOffset(Offset) : nullptr;
    return Unit && Units.contains(Unit->getOffset());
  }

  void startOver() {
    Units.clear();
    UnitBytes = 0;
    Context = Object ? openDWARF(*Object) : nullptr;
  }

  llvm::DWARFDie dieAt(uint64_t Offset) {
    if (!Context)
      startOver();
    llvm::DWARFUnit *Unit =
        Context ? Context->getUnitForOffset(Offset) : nullptr;
    if (!Unit)
      return {};
    if (!Units.contains(Unit->getOffset())) {
      if (!Units.empty() && UnitBytes + Unit->getLength() >
                                limits::debug::kDWARFReaderUnitBytes) {
        startOver();
        Unit = Context ? Context->getUnitForOffset(Offset) : nullptr;
        if (!Unit)
          return {};
      }
      Units.insert(Unit->getOffset());
      UnitBytes += Unit->getLength();
    }
    return Unit->getDIEForOffset(Offset);
  }
};

DWARFReaderPool::DWARFReaderPool(llvm::MemoryBufferRef Object,
                                 uint64_t LargestUnit)
    : Object(Object), LargestUnit(LargestUnit) {}

DWARFReaderPool::~DWARFReaderPool() = default;

unsigned DWARFReaderPool::mostReaders() const {
  const uint64_t Holding = limits::debug::kDWARFReadersUnitBytes /
                           std::max<uint64_t>(LargestUnit, 1);
  return static_cast<unsigned>(
      std::clamp<uint64_t>(Holding, 1, std::max(workerThreadCount(), 1u)));
}

std::unique_ptr<DWARFReaderPool::Reader>
DWARFReaderPool::borrow(uint64_t Offset) {
  const unsigned Most = mostReaders();
  std::unique_lock<std::mutex> Guard(Mutex);
  GivenBack.wait(Guard, [&] { return !Idle.empty() || Made < Most; });
  if (Idle.empty()) {
    auto Fresh = std::make_unique<Reader>();
    ++Made;
    return Fresh;
  }
  // One that holds the unit parses nothing; else the one idle for longest
  // loses the units read longest ago.
  auto Chosen = llvm::find_if(Idle, [&](const auto &Candidate) {
    return Candidate->holdsUnitOf(Offset);
  });
  if (Chosen == Idle.end())
    Chosen = Idle.begin();
  std::unique_ptr<Reader> Borrowed = std::move(*Chosen);
  Idle.erase(Chosen);
  return Borrowed;
}

void DWARFReaderPool::giveBack(std::unique_ptr<Reader> Borrowed) {
  {
    std::lock_guard<std::mutex> Guard(Mutex);
    Idle.push_back(std::move(Borrowed));
  }
  GivenBack.notify_one();
}

void DWARFReaderPool::withDIE(uint64_t Offset,
                              llvm::function_ref<void(llvm::DWARFDie)> Use) {
  struct Loan {
    DWARFReaderPool &Pool;
    std::unique_ptr<Reader> Borrowed;
    ~Loan() { Pool.giveBack(std::move(Borrowed)); }
  } Loaned{*this, borrow(Offset)};
  Reader &Lent = *Loaned.Borrowed;
  if (!Lent.Object) {
    auto Read = llvm::object::ObjectFile::createObjectFile(Object);
    if (Read)
      Lent.Object = std::move(*Read);
    else
      llvm::consumeError(Read.takeError());
  }
  Use(Lent.dieAt(Offset));
}

} // namespace neverd
