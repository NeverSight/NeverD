//===- LinuxKernelPerNet.cpp - Guest network namespace callbacks ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One init_net, one pernet registration. Run the module's own callbacks
/// on the guest CPU. Expose a private net_generic slot only for their
/// lifetime. No namespace or network activity reaches the host.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using namespace llvm::support::endian;
using Outputs = llvm::SmallVector<KernelServices::WordOutput, 16>;
constexpr auto Allocator = KernelHeap::Allocator::NetworkNamespace;
constexpr uint32_t GFPZero = 0x100;
constexpr uint64_t PoisonNext = 0xdead000000000100;
constexpr uint64_t PoisonPrev = 0xdead000000000122;

// The first three slots hold the length, padding and rcu_head. The kernel
// starts with 13 slots and increases the maximum to fit the assigned ID.
unsigned slots(unsigned ID) { return std::max(13u, ID + 1); }

void pointer(Outputs &O, uint64_t A, uint64_t V) {
  O.push_back({A, uint32_t(V)});
  O.push_back({A + 4, uint32_t(V >> 32)});
}
void links(Outputs &O, uint64_t A, uint64_t Node) {
  pointer(O, A, Node);
  pointer(O, A + 8, Node);
}
void unlinkOps(Outputs &O, uint64_t A, uint64_t List) {
  pointer(O, A, PoisonNext);
  pointer(O, A + 8, PoisonPrev);
  links(O, List, List);
}
llvm::Error release(KernelServices &S, ExecutionBackend &CPU, uint64_t A) {
  return S.Heap.release(CPU, A, 0, S.Transferred, {}, Allocator);
}
llvm::Error unchanged(KernelServices &S, ExecutionBackend &CPU, uint64_t A,
                      llvm::ArrayRef<uint8_t> Bytes, llvm::StringRef What) {
  auto Equal = S.matchesInput(CPU, A, Bytes, What);
  if (!Equal)
    return Equal.takeError();
  if (!*Equal)
    return failure("pernet " + What + " mismatch");
  return llvm::Error::success();
}
} // namespace

llvm::Error KernelDrivers::decodePerNet(const j::Object &O) {
  PerNet P;
  P.Subsystem = O.get("pernet_subsys") != nullptr;
  llvm::StringRef Kind = P.Subsystem ? "pernet_subsys" : "pernet_device";
  if (auto E = keys(O, {Kind, "init", "exit", "id_symbol", "id", "private_size",
                        "gen_offset", "dependency_id", "net_size",
                        "proc_net_offset"}))
    return E;
  for (const auto &R : Records)
    if (std::holds_alternative<PerNet>(R.Resource))
      return failure("expected a single pernet registration");
  auto Symbol = text(O, Kind, MaxNameBytes);
  if (!Symbol)
    return Symbol.takeError();
  Record R;
  R.Kind = Kind.str();
  R.Symbol = std::move(*Symbol);
  if (auto E = R.readDependency(O))
    return E;
  auto Exit = text(O, "exit", MaxNameBytes);
  if (!Exit)
    return Exit.takeError();
  P.Exit = std::move(*Exit);
  if (O.get("init")) {
    auto Init = text(O, "init", MaxNameBytes);
    if (!Init)
      return Init.takeError();
    if (*Init == P.Exit)
      return failure("pernet callbacks must be distinct");
    P.Init = std::move(*Init);
  }
  if (O.get("id_symbol") || O.get("id") || O.get("private_size") ||
      O.get("gen_offset")) {
    if (P.Init.empty())
      return failure("exit-only pernet operations have no private storage");
    auto IDSymbol = text(O, "id_symbol", MaxNameBytes);
    if (!IDSymbol)
      return IDSymbol.takeError();
    auto ID = number(O.get("id"), "pernet ID");
    if (!ID)
      return ID.takeError();
    auto PrivateSize = number(O.get("private_size"), "pernet private_size");
    if (!PrivateSize)
      return PrivateSize.takeError();
    auto Gen = number(O.get("gen_offset"), "pernet gen_offset");
    if (!Gen)
      return Gen.takeError();
    if (*IDSymbol == R.Symbol || *ID < 3 || *ID > 511 || !*PrivateSize ||
        *PrivateSize > 65536 || !*Gen || *Gen % 8 || *Gen > PageSize - 8)
      return failure(
          "invalid pernet callbacks, ID, private_size or gen_offset");
    P.IDSymbol = std::move(*IDSymbol);
    P.ID = *ID;
    P.PrivateSize = *PrivateSize;
    P.GenOffset = *Gen;
  }
  if (O.get("net_size") || O.get("proc_net_offset")) {
    auto Size = number(O.get("net_size"), "pernet net_size");
    if (!Size)
      return Size.takeError();
    auto Offset = number(O.get("proc_net_offset"), "pernet proc_net_offset");
    if (!Offset)
      return Offset.takeError();
    if (P.ID || P.Init.empty() || *Size < 16 || *Size > 65536 || *Size % 8 ||
        !*Offset || *Offset % 8 || *Offset > *Size - 8)
      return failure("invalid pernet namespace layout");
    P.NetSize = *Size;
    P.ProcNetOffset = *Offset;
  }
  R.Resource = std::move(P);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

llvm::Expected<const KernelDriverModules::Source *>
KernelDrivers::perNetTimerOwner(const KernelDriverModules &Modules,
                                unsigned Offset, unsigned Size) const {
  for (const auto &R : Records) {
    const auto *P = std::get_if<PerNet>(&R.Resource);
    if (!P || !P->NetSize)
      continue;
    if (Offset > P->NetSize || Size > P->NetSize - Offset ||
        (Offset < P->ProcNetOffset + 8 && P->ProcNetOffset < Offset + Size))
      return failure("pernet timer outside namespace or overlapping proc_net");
    if (const auto *M = Modules.lookup(R.Dependency))
      return M;
  }
  return failure("pernet timer requires a pernet namespace layout");
}

void KernelDrivers::PerNet::report(j::Object &O) const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  O["exit"] = Exit;
  O["exit_address"] = Hex(ExitAddress);
  O["init_net"] = Hex(Net);
  if (RtnlLocked || RtnlPairs) {
    O["rtnl_locked"] = RtnlLocked;
    O["rtnl_pairs"] = Hex(RtnlPairs);
  }
  if (!Init.empty()) {
    O["init"] = Init;
    O["init_address"] = Hex(InitAddress);
  }
  if (NetSize) {
    O["net_size"] = NetSize;
    O["proc_net_offset"] = ProcNetOffset;
    O["proc_net"] = Hex(ProcNet);
  }
  if (!ID)
    return;
  O["id_symbol"] = IDSymbol;
  O["id_address"] = Hex(IDAddress);
  O["id"] = ID;
  O["private_size"] = PrivateSize;
  O["gen_offset"] = GenOffset;
  if (Head) {
    O["net_generic"] = Hex(generic());
    O["private_data"] = Hex(Data);
  }
}

llvm::Error KernelDrivers::checkPerNet(KernelServices &S, ExecutionBackend &CPU,
                                       const Record &R, bool Unlinked) const {
  const auto &P = std::get<PerNet>(R.Resource);
  // LP64 operations with or without the extra RTNL callback.
  // Leave unsupported pre_exit and batch callbacks strictly null.
  std::vector<uint8_t> Ops(R.Size);
  if (P.Head) {
    write64le(Ops.data(), Unlinked ? PoisonNext : P.Head);
    write64le(Ops.data() + 8, Unlinked ? PoisonPrev : P.Head);
  }
  write64le(Ops.data() + 16, P.InitAddress);
  write64le(Ops.data() + 32, P.ExitAddress);
  write64le(Ops.data() + R.Size - 16, P.IDAddress);
  write64le(Ops.data() + R.Size - 8, P.PrivateSize);
  if (auto E = unchanged(S, CPU, R.Address, Ops, "operations"))
    return E;
  if (P.ID) {
    auto ID =
        readKernelWord<uint32_t>(CPU, P.IDAddress, S.Transferred, "pernet ID");
    if (!ID)
      return ID.takeError();
    auto Root =
        readKernelWord(CPU, P.Net + P.GenOffset, S.Transferred, "init_net.gen");
    if (!Root)
      return Root.takeError();
    if (*Root != P.generic() || *ID != (P.Head ? P.ID : 0))
      return failure("pernet ID or init_net.gen mismatch");
  }
  if (!P.Head)
    return llvm::Error::success();
  if (P.ProcNet) {
    auto Root = readKernelWord(CPU, P.Net + P.ProcNetOffset, S.Transferred,
                               "init_net.proc_net");
    if (!Root)
      return Root.takeError();
    if (*Root != P.ProcNet)
      return failure("pernet proc_net mismatch");
  }
  std::vector<uint8_t> Table(16 + (P.ID ? slots(P.ID) * 8 : 0));
  uint64_t Node = Unlinked ? P.Head : R.Address;
  write64le(Table.data(), Node);
  write64le(Table.data() + 8, Node);
  if (P.ID) {
    write32le(Table.data() + 16, slots(P.ID));
    write64le(Table.data() + 16 + P.ID * 8, P.Data);
  }
  return unchanged(S, CPU, P.Head, Table, "namespace table");
}

llvm::Expected<bool> KernelDrivers::handlePerNet(KernelServices &S,
                                                 ExecutionBackend &CPU,
                                                 const IntegerABI &ABI,
                                                 llvm::StringRef Name,
                                                 uint64_t Address) {
  if (PendingCall)
    return failure("nested pernet registration");
  const bool Subsystem = Name.ends_with("_subsys");
  if (Name.starts_with("unregister_")) {
    for (size_t I = 0; I < Next; ++I) {
      const auto &R = Records[I];
      auto *P = std::get_if<PerNet>(&R.Resource);
      if (!P || P->Subsystem != Subsystem || !R.active() ||
          R.Address != Address)
        continue;
      if (auto E = checkPerNet(S, CPU, R, false))
        return std::move(E);
      Outputs O;
      unlinkOps(O, Address, P->Head);
      if (auto E = S.storeWords(CPU, O))
        return std::move(E);
      PendingCall = DriverCall{DriverCall::NetExit, P->ExitAddress, P->Net, I};
      return true;
    }
    return failure("no matching active pernet registration");
  }
  if (Next >= Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  auto &R = Records[Next];
  auto *P = std::get_if<PerNet>(&R.Resource);
  if (!P || P->Subsystem != Subsystem || R.Address != Address)
    return registrationError(Name, "pernet registration mismatch");
  if (auto E = checkPerNet(S, CPU, R, false))
    return std::move(E);
  if (P->ProcNet)
    if (auto E = checkUnmapped(CPU, P->ProcNet, "proc_net"))
      return std::move(E);
  // The list head is present even when ops_init has no work to do.
  // Only an operation with an ID needs a generic array and private data.
  auto Head = S.Heap.allocate(CPU, 16 + (P->ID ? slots(P->ID) * 8 : 0), GFPZero,
                              S.Transferred, {}, Allocator);
  if (!Head)
    return Head.takeError();
  if (!*Head)
    return failure("insufficient guest heap for pernet namespace table");
  Outputs O;
  links(O, *Head, Address);
  links(O, Address, *Head);
  uint64_t Storage = 0;
  if (unsigned Size = P->ID ? P->PrivateSize : P->NetSize) {
    auto Data =
        S.Heap.allocate(CPU, Size, GFPZero, S.Transferred, {}, Allocator);
    if (!Data)
      return llvm::joinErrors(Data.takeError(), release(S, CPU, *Head));
    if (!*Data)
      return llvm::joinErrors(
          failure("insufficient guest heap for pernet data"),
          release(S, CPU, *Head));
    Storage = *Data;
  }
  if (P->ProcNet)
    pointer(O, Storage + P->ProcNetOffset, P->ProcNet);
  if (P->ID) {
    uint64_t Generic = *Head + 16;
    O.push_back({P->IDAddress, P->ID});
    O.push_back({Generic, slots(P->ID)});
    pointer(O, Generic + P->ID * 8, Storage);
    pointer(O, P->Net + P->GenOffset, Generic);
  }
  if (auto E = S.storeWords(CPU, O)) {
    if (Storage)
      E = llvm::joinErrors(std::move(E), release(S, CPU, Storage));
    return llvm::joinErrors(std::move(E), release(S, CPU, *Head));
  }
  P->Head = *Head;
  P->Data = Storage;
  if (P->NetSize) {
    P->Net = Storage;
    S.Timers.attachPerNet(P->Net);
  }
  if (P->InitAddress) {
    PendingCall = DriverCall{DriverCall::NetInit, P->InitAddress, P->Net, Next};
    // The callback itself consumes the following proc_net_mkdir record.
    if (P->ProcNet)
      ++Next;
  } else {
    ++Next;
    if (auto E = CPU.writeRegister(ABI.info().Result, {0, 0}))
      return std::move(E);
  }
  return true;
}

llvm::Error KernelDrivers::finishPerNet(KernelServices &S,
                                        ExecutionBackend &CPU,
                                        const IntegerABI &ABI,
                                        const DriverCall &Call) {
  auto &R = Records[Call.Index];
  auto &P = std::get<PerNet>(R.Resource);
  const bool Exit = Call.Action == DriverCall::NetExit;
  if (P.RtnlLocked)
    return failure("pernet exit returned holding the RTNL lock");
  if (auto E = checkPerNet(S, CPU, R, Exit))
    return E;
  int32_t Status = 0;
  if (!Exit) {
    auto V = CPU.readRegister(ABI.info().Result);
    if (!V)
      return V.takeError();
    Status = int32_t((*V)[0]);
    if (Status > 0 || Status < -4095)
      return failure("invalid pernet init status");
  }
  if (Exit || Status) {
    if (P.ProcNet && Call.Index + 1 < Next && Records[Call.Index + 1].active())
      return failure("pernet callback left a proc directory registered");
    if (P.NetSize)
      if (auto E = S.Timers.detachPerNet(S, CPU))
        return E;
    // An unsuccessful init never invokes exit. Unlink even when the
    // operation did not reserve a slot in net_generic.
    Outputs O;
    if (!Exit)
      unlinkOps(O, R.Address, P.Head);
    if (P.ID) {
      pointer(O, P.Net + P.GenOffset, 0);
      pointer(O, P.generic() + P.ID * 8, 0);
    }
    if (!O.empty()) {
      if (auto E = S.storeWords(CPU, O))
        return E;
    }
    if (P.Data) {
      if (auto E = release(S, CPU, P.Data))
        return E;
    }
    if (auto E = release(S, CPU, P.Head))
      return E;
  }
  if (Exit)
    R.Released = ++Releases;
  else {
    R.Error = unsigned(-Status);
    if (!P.ProcNet)
      ++Next;
  }
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
