//===- WasmRecovery.cpp - C of a WebAssembly module -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C writer reads names and data through an image: the carrier's image
/// of a module holds its linear memory's active data segments at their
/// addresses, its globals' initial values at theirs, and a symbol for each
/// function and global.
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/WasmRecovery.h"

#include "VMDocumentSources.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/high/HighPointerTypeInference.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/SourceCallOccurrence.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/Wasm/WasmLowering.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Wasm/WasmCode.h"
#include "neverd/loader/Wasm/WasmModule.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/VMDocument.h"
#include "neverd/pipeline/WasmAnalysis.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>

namespace neverd {
namespace {

/// The bytes of a WebAssembly page.
constexpr uint64_t kWasmPageBytes = 65536;

using wasm::ConstantExpr;
using wasm::DataSegment;
using wasm::ExternalKind;
using wasm::WasmLayout;

/// \p Text as a C identifier.
std::string identifier(llvm::StringRef Text) {
  std::string Name;
  for (char C : Text)
    Name += llvm::isAlnum(C) || C == '_' ? C : '_';
  if (Name.empty() || llvm::isDigit(Name.front()))
    Name.insert(Name.begin(), '_');
  return Name;
}

/// The C name of each function and global, unique within the module.
struct Names {
  std::map<va_t, std::string> Functions;
  std::vector<std::string> Globals;
  std::vector<std::string> Tables;
  // Keep inventory and --function stable when C needs a private spelling.
  std::map<va_t, std::string> Labels;
  const std::string &label(va_t Entry) const {
    auto It = Labels.find(Entry);
    return It == Labels.end() ? Functions.at(Entry) : It->second;
  }
};

// Only the exact display types issued below may supply record definitions.
// Padding is opaque and no alignment can be inferred from a Wasm memarg.
struct FieldDefinitions {
  llvm::StringSet<> Reserved;
  std::set<TypeRef> Issued;

  CRecordDefinitions render(const std::vector<TypeRef> &Types) const {
    CRecordDefinitions Out;
    llvm::raw_string_ostream OS(Out.Text);
    for (const auto &T : Types) {
      if (!Issued.count(T) || !Out.Records.emplace(T->SourceName, false).second)
        continue;
      const auto &Name = T->SourceName;
      Out.Tags[Name] = false;
      Out.Types.push_back(Name);
      if (Out.Records.size() == 1)
        OS << "/* Inferred linear-memory views. Field suffixes are byte "
              "offsets. */\n"
              "#pragma pack(push, 1)\n";
      OS << "struct " << Name << " {\n";
      unsigned End = 0;
      for (size_t K = 0; K < T->FieldDisplayNames.size(); ++K) {
        const auto Offset = T->FieldDisplayOffsets[K];
        const auto Bytes = T->FieldDisplayTypes[K]->Size;
        if (End < Offset)
          OS << "    uint8_t _gap_" << End << "[" << Offset - End << "];\n";
        OS << "    uint" << 8 * Bytes << "_t " << T->FieldDisplayNames[K]
           << ";\n";
        End = Offset + Bytes;
      }
      // An array element needs its full stride, including trailing gaps.
      if (End < T->Size)
        OS << "    uint8_t _gap_" << End << "[" << T->Size - End << "];\n";
      OS << "};\n";
    }
    if (!Out.Records.empty())
      OS << "#pragma pack(pop)\n";
    return Out;
  }
};

// A path describes a display view, not an alias class or a host pointer.
// Each intervening i32.load begins a separate record. Only integer accesses
// whose exact carrier address survives HighIR can use the view.
struct FieldViews {
  using Path = std::vector<uint32_t>;
  // A callee parameter may share a display layout only if every direct
  // binding observed in this unit agrees on one caller path. A call with
  // unknown provenance vetoes the association, including a second call
  // passing a different object with the same field offsets.
  using Formal = std::pair<uint32_t, uint32_t>;
  using Actual = std::pair<uint32_t, Path>;
  using Bindings = std::map<Formal, std::optional<Actual>>;
  struct Layout {
    std::map<uint32_t, unsigned> Widths;
    bool Conflict = false, Used = false;
    TypeRef Pointer;
    Layout *Parent = nullptr;

    void add(uint32_t Offset, uint32_t Width) {
      auto [It, Added] = Widths.emplace(Offset, Width);
      if ((!Added && It->second != Width) || Offset + Width > UINT16_MAX ||
          Offset % Width)
        Conflict = true;
      if (Added && ((It != Widths.begin() &&
                     std::prev(It)->first + std::prev(It)->second > Offset) ||
                    (std::next(It) != Widths.end() &&
                     Offset + Width > std::next(It)->first)))
        Conflict = true;
    }

    Layout *representative() {
      Layout *L = this;
      while (L->Parent) {
        if (L->Parent->Parent)
          L->Parent = L->Parent->Parent;
        L = L->Parent;
      }
      return L;
    }
  };
  struct Site {
    Layout *Record;
    uint32_t Displacement;
    uint8_t Width;
    bool Load;
    uint32_t Base = 0;
    bool Mask = false;
    uint32_t Stride = 0;
    uint32_t Member = 0;
  };
  // Equal element sizes at different bases do not imply the same layout.
  std::map<std::pair<uint32_t, uint32_t>, Layout> Arrays;
  // Group displacement-only accesses only when they share the exact
  // multiplication in this function, never merely equal index bounds.
  std::map<uint64_t, std::vector<uint64_t>> Products;
  std::map<Path, Layout> Records;
  std::map<uint64_t, Site> Sites;

  static Path path(const wasm::Origin *V) {
    Path Key;
    while (V && V->Source == wasm::Origin::Load && V->Code == 0x28 &&
           V->Index == 0 && V->Immediate <= UINT16_MAX) {
      Key.push_back(uint32_t(V->Immediate));
      V = V->Base;
    }
    if (!V || V->Source != wasm::Origin::Parameter)
      return {};
    Key.push_back(V->Index);
    std::reverse(Key.begin(), Key.end());
    return Key;
  }

  void observe(const wasm::FlowEvent &Event, Bindings &Incoming) {
    const auto &I = Event.Op;
    if (Event.What == wasm::FlowEvent::Argument) {
      auto Key = path(Event.Value);
      std::optional<Actual> A;
      if (!Key.empty())
        A.emplace(Event.Function, std::move(Key));
      auto [It, Added] = Incoming.try_emplace({I.Index, Event.Index}, A);
      if (!Added && It->second != A)
        It->second.reset();
      return;
    }
    if (Event.What != wasm::FlowEvent::Access || I.Index)
      return;
    if (Event.Via.empty() && I.Atomic == wasm::AtomicOp::None &&
        (I.Operand == wasm::ValueType::I32 ||
         I.Operand == wasm::ValueType::I64)) {
      if (const auto Index = wasm::indexedAddress(Event.Value)) {
        if (Index->HasBase && (Index->MayWrap || !Index->Base ||
                               Index->Base->Source != wasm::Origin::Integer))
          return;
        const auto Base = Index->HasBase ? uint32_t(Index->Base->Immediate) : 0;
        if ((!Base && !I.Constant) || I.Constant > UINT32_MAX)
          return;
        const auto Stride = Index->Stride;
        Site Access{nullptr, uint32_t(I.Constant), I.AccessBytes, I.PushesValue,
                    Base,    Index->MayWrap,       Stride};
        if (Stride != I.AccessBytes) {
          // A record view promises an exact size. The access must fit a
          // single element, and padding cannot repair a wrapping product.
          if (Index->MayWrap || Stride > UINT16_MAX)
            return;
          if (!Base && !Index->HasBase &&
              Event.Value->Function == Event.Function)
            Products[Event.Value->Offset].push_back(I.Offset);
          else
            bindElement(Access, Base ? Base : Access.Displacement);
        }
        Sites.emplace(I.Offset, Access);
        return;
      }
    }
    if (I.Constant > UINT16_MAX)
      return;
    auto Key = path(Event.Value);
    if (Key.empty())
      return;
    auto &L = Records[Key];
    const auto Offset = uint32_t(I.Constant);
    if (I.Atomic != wasm::AtomicOp::None ||
        (I.Operand != wasm::ValueType::I32 &&
         I.Operand != wasm::ValueType::I64))
      L.Conflict = true;
    L.add(Offset, I.AccessBytes);
    if (Event.Via.empty()) {
      L.Used = true;
      Sites.emplace(I.Offset, Site{&L, Offset, I.AccessBytes, I.PushesValue});
    }
  }

  // Tracing a caller has already gathered the accesses in each expanded
  // callee. Share only complete supersets, never extend a layout by guessing
  // from an equal offset, a table slot or a truncated call path.
  void associate(uint32_t F, const Bindings &Incoming,
                 std::map<uint32_t, FieldViews> &All) {
    for (auto &[Key, L] : Records) {
      if (L.Conflict)
        continue;
      auto It = Incoming.find({F, Key.front()});
      if (It == Incoming.end() || !It->second)
        continue;
      const auto &[Caller, Prefix] = *It->second;
      auto Parent = All.find(Caller);
      if (Parent == All.end() || Caller == F)
        continue;
      Path P = Prefix;
      P.insert(P.end(), Key.begin() + 1, Key.end());
      auto To = Parent->second.Records.find(P);
      if (To == Parent->second.Records.end() || To->second.Conflict)
        continue;
      auto &Outer = To->second;
      if (!llvm::all_of(L.Widths, [&](const auto &Member) {
            auto Found = Outer.Widths.find(Member.first);
            return Found != Outer.Widths.end() &&
                   Found->second == Member.second;
          }))
        continue;
      auto *Root = Outer.representative();
      if (Root == &L)
        continue;
      Root->Used |= L.Used;
      L.Parent = Root;
    }
  }

  void bindElement(Site &Access, uint32_t Start) {
    auto &Element = Arrays[{Start, Access.Stride}];
    Access.Member = Access.Base + Access.Displacement - Start;
    if (uint64_t(Access.Member) + Access.Width > Access.Stride)
      Element.Conflict = true;
    else
      Element.add(Access.Member, Access.Width);
    Access.Record = &Element;
  }

  void finish(uint32_t F, FieldDefinitions &Definitions) {
    for (auto &[_, Offsets] : Products) {
      llvm::sort(Offsets, [&](uint64_t A, uint64_t B) {
        return Sites.at(A).Displacement < Sites.at(B).Displacement;
      });
      uint32_t Start = Sites.at(Offsets.front()).Displacement;
      for (uint64_t Offset : Offsets) {
        auto &Access = Sites.at(Offset);
        if (Access.Displacement - Start >= Access.Stride)
          Start = Access.Displacement;
        bindElement(Access, Start);
      }
    }
    const auto materialize = [&](Layout &L, const std::string &Name,
                                 unsigned Extent) {
      if (Definitions.Reserved.count(Name))
        return;
      auto Record = NdType::makeNamedRecord(Name, uint16_t(Extent));
      for (auto [Offset, Width] : L.Widths) {
        Record->FieldDisplayOffsets.push_back(uint16_t(Offset));
        Record->FieldDisplayNames.push_back("field_" + std::to_string(Offset));
        Record->FieldDisplayTypes.push_back(NdType::makeInt(Width, false));
      }
      L.Pointer = NdType::makePtr(Record);
      Definitions.Issued.insert(Record);
    };
    for (auto &[Key, L] : Records) {
      if (L.Parent || !L.Used || L.Conflict)
        continue;
      const auto &Last = *L.Widths.rbegin();
      const unsigned Extent = Last.first + Last.second;
      std::string Name = "nd_record_f" + std::to_string(F) + "_p" +
                         std::to_string(Key.front());
      for (size_t N = 1; N < Key.size(); ++N)
        Name += "_at" + std::to_string(Key[N]);
      materialize(L, Name, Extent);
    }
    for (auto &[Key, L] : Arrays) {
      const auto [Base, Stride] = Key;
      if (!L.Conflict)
        materialize(L,
                    "nd_element_f" + std::to_string(F) + "_at" +
                        std::to_string(Base) + "_s" + std::to_string(Stride),
                    Stride);
    }
  }

  // A captured scaled address can read its original index again only if
  // they are assigned together. A syntactically unique assignment alone
  // could still run repeatedly in a loop.
  struct Captures {
    struct Definition {
      const HighStmt *Write = nullptr, *Next = nullptr;
    };
    std::map<HighSourceLocalIdentity, Definition> Definitions;
    std::set<const HighStmt *> Replaced;
    std::map<const HighStmt *, const HighStmt *> StorePrefix;
    std::set<va_t> Targets;

    void collect(const HighFunc &F) {
      const auto Graph = buildHighSourceFlowGraph(F);
      if (!Graph.Diagnostics.Complete)
        return;
      Targets = gotoTargets(F.Body);
      std::vector<unsigned> Incoming(Graph.Nodes.size());
      for (const auto &Node : Graph.Nodes)
        for (auto To : Node.Successors)
          ++Incoming[To];
      for (const auto &Node : Graph.Nodes) {
        const auto *S = Node.Statement;
        if (!S || S->Kind != StmtKind::Assign || !S->Dst ||
            S->Dst->Kind != ExprKind::Var)
          continue;
        auto [It, Added] =
            Definitions.try_emplace(highSourceLocalIdentity(S->Dst->Var));
        if (!Added || S->IsPhiCopy || S->KeepsName) {
          It->second = {};
          continue;
        }
        It->second.Write = S;
        if (Node.Successors.size() != 1)
          continue;
        It->second.Next = Graph.Nodes[Node.Successors.front()].Statement;
        // A run of plain stores immediately following the scale cannot
        // change an SSA index, even if that index is loop-carried. Stop
        // at another incoming edge or the first non-store.
        auto To = Node.Successors.front();
        while (Incoming[To] == 1) {
          const auto &Next = Graph.Nodes[To];
          const auto *Store = Next.Statement;
          if (!Store || Store->Kind != StmtKind::Store ||
              !StorePrefix.emplace(Store, S).second ||
              Next.Successors.size() != 1)
            break;
          To = Next.Successors.front();
        }
      }
    }

    const Definition *definition(const ExprPtr &E) const {
      if (E->Kind != ExprKind::Var || E->Var.Kind != MedVar::Temp ||
          E->Var.RenameTag >= 0)
        return nullptr;
      auto It = Definitions.find(highSourceLocalIdentity(E->Var));
      return It != Definitions.end() && It->second.Write ? &It->second
                                                         : nullptr;
    }

    void removeDead(HighFunc &F) {
      if (Replaced.empty())
        return;
      HighExprSet Seen;
      auto read = [&](auto &&Self, const ExprPtr &E) -> void {
        if (!E || !Seen.insert(E.get()).second)
          return;
        if (const auto *D = definition(E))
          Replaced.erase(D->Write);
        E->forEachChildExpr([&](const auto &Child) { Self(Self, Child); });
      };
      walkStmts(F.Body, [&](const HighStmt &S) {
        forEachRhsExpr(S, [&](const auto &E) { read(read, E); });
      });
      walkStmts(F.Body, [&](HighStmt &S) {
        if (Replaced.count(&S) && !Targets.count(S.Addr))
          S = HighStmt();
      });
    }
  };

  // A memory displacement is added after the 32-bit computation. Pull a
  // constant base out of the computation only when the sum cannot wrap.
  // A lone shift can wrap: mask its index before widening, exactly retaining
  // the bits which would survive that shift.
  static void projectIndex(ExprPtr &Address, const ExprPtr &Wide, const Site &S,
                           Captures &Saved, const HighStmt *Store) {
    if (Wide->Kind != ExprKind::UnaryOp || Wide->Op != NdOp::INT_ZEXT ||
        Wide->Operands.size() != 1 || !Wide->Operands[0]->Type ||
        Wide->Operands[0]->Type->Size != 4)
      return;
    ExprPtr Scale = Wide->Operands[0];
    const auto *Capture = Saved.definition(Scale);
    if (Capture)
      Scale = Capture->Write->Val;
    if (S.Base) {
      if (Scale->Kind != ExprKind::BinOp || Scale->Op != NdOp::INT_ADD ||
          Scale->Operands.size() != 2)
        return;
      const auto &A = Scale->Operands[0], &B = Scale->Operands[1];
      if (A->Kind == ExprKind::Const && uint32_t(A->ConstVal) == S.Base)
        Scale = B;
      else if (B->Kind == ExprKind::Const && uint32_t(B->ConstVal) == S.Base)
        Scale = A;
      else
        return;
    }
    // The product can be captured separately from the addition.
    const auto *Product = Saved.definition(Scale);
    if (Product)
      Scale = Product->Write->Val;
    if (Scale->Kind != ExprKind::BinOp || Scale->Operands.size() != 2 ||
        !Scale->Type || Scale->Type->Size != 4)
      return;
    ExprPtr Index = Scale->Operands[0], Factor = Scale->Operands[1];
    if (Scale->Op == NdOp::INT_MULT && Index->Kind == ExprKind::Const)
      std::swap(Index, Factor);
    if (!Index->Type || Index->Type->Size != 4 ||
        Factor->Kind != ExprKind::Const)
      return;
    if (Scale->Op == NdOp::INT_LEFT && Factor->ConstVal < 32) {
      if ((1u << Factor->ConstVal) != S.Stride)
        return;
    } else if (Scale->Op != NdOp::INT_MULT || Factor->ConstVal != S.Stride)
      return;
    if (Product || Capture) {
      if (Product && Capture && Product->Next != Capture->Write)
        return;
      const auto *First = Product ? Product : Capture;
      const auto *Source = Saved.definition(Index);
      const bool Parameter =
          Index->Kind == ExprKind::Var && Index->Var.Kind == MedVar::Param &&
          Index->Var.RenameTag < 0 &&
          !Saved.Definitions.count(highSourceLocalIdentity(Index->Var));
      if (!Parameter && (!Source || Source->Next != First->Write)) {
        const auto It = Saved.StorePrefix.find(Store);
        if (!Store || It == Saved.StorePrefix.end() ||
            It->second != First->Write || Index->Kind != ExprKind::Var ||
            Index->Var.Kind != MedVar::Temp ||
            highSourceLocalIdentity(Index->Var) ==
                highSourceLocalIdentity(First->Write->Dst->Var))
          return;
      }
      if (Product)
        Saved.Replaced.insert(Product->Write);
      if (Capture)
        Saved.Replaced.insert(Capture->Write);
    }
    auto scalar = [](uint64_t N, unsigned Bytes) {
      return HighExpr::makeConst(N, Bytes, ConstantAddressProvenance::Scalar);
    };
    if (S.Mask) {
      Index = HighExpr::makeBinop(NdOp::INT_AND, Index,
                                  scalar(UINT32_MAX / S.Stride, 4));
      Index->Type = NdType::makeInt(4, false);
    }
    auto Scale64 = HighExpr::makeUnary(NdOp::INT_ZEXT, Index);
    Scale64->Type = NdType::makeInt(8, false);
    auto Offset =
        HighExpr::makeBinop(NdOp::INT_MULT, Scale64, scalar(S.Stride, 8));
    auto Base = scalar(uint64_t(S.Base) + S.Displacement - S.Member, 8);
    Address = HighExpr::makeBinop(NdOp::INT_ADD, Base, Offset);
    Address->Type = NdType::makeInt(8, false);
    if (S.Member)
      Address =
          HighExpr::makeBinop(NdOp::INT_ADD, Address, scalar(S.Member, 8));
    Address->SourcePointerType =
        S.Record ? S.Record->Pointer
                 : NdType::makePtr(NdType::makeInt(S.Width, false));
  }

  void bind(ExprPtr &Address, TypeRef Value, uint64_t Offset, bool Load,
            Captures &Saved, const HighStmt *Store = nullptr) const {
    auto It = Sites.find(Offset);
    if (It == Sites.end() || !Address || !Value)
      return;
    const auto &S = It->second;
    if (Load != S.Load || Value->Kind != NdTypeKind::Int ||
        Value->Size != S.Width)
      return;
    ExprPtr Base = Address;
    if (S.Displacement) {
      if (Address->Kind != ExprKind::BinOp || Address->Op != NdOp::INT_ADD ||
          Address->Operands.size() != 2 ||
          Address->Operands[1]->Kind != ExprKind::Const ||
          Address->Operands[1]->ConstVal != S.Displacement)
        return;
      Base = Address->Operands[0];
    }
    if (!Base->Type || Base->Type->Size != 8 ||
        Base->Type->Kind != NdTypeKind::Int)
      return;
    if (S.Stride) {
      if (!S.Record || S.Record->Pointer)
        projectIndex(Address, Base, S, Saved, Store);
      return;
    }
    const auto &Pointer = S.Record->representative()->Pointer;
    if (!Pointer)
      return;
    // Keep the numeric address and its zero-extension. The emitter applies
    // the record view at this use only, never to an integer parameter.
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->CastTo = View->Type = Base->Type;
    View->Operands = {Base};
    View->SourcePointerType = Pointer;
    if (!S.Displacement) {
      Address = std::move(View);
      return;
    }
    Address = std::make_shared<HighExpr>(*Address);
    Address->Operands[0] = std::move(View);
  }

  struct LoadSite {
    std::weak_ptr<HighExpr> Expr;
    uint64_t Offset;
  };
  std::map<const HighExpr *, LoadSite> Loads;

  void track(MedToHighConverter &High) {
    High.setExpressionObserver([this](const MedOp &Op, const ExprPtr &E) {
      if (Op.Opcode == NdOp::LOAD && E->Kind == ExprKind::Load &&
          Sites.count(WasmLayout::codeOffset(Op.Addr)))
        Loads[E.get()] = {E, WasmLayout::codeOffset(Op.Addr)};
    });
    High.setExpressionCloneObserver(
        [this](const ExprPtr &From, const ExprPtr &To) {
          if (auto It = Loads.find(From.get());
              It != Loads.end() && !It->second.Expr.expired())
            Loads[To.get()] = {To, It->second.Offset};
        });
  }

  void apply(HighFunc &Function) const {
    Captures Saved;
    if (llvm::any_of(
            Sites, [](const auto &Entry) { return Entry.second.Stride != 0; }))
      Saved.collect(Function);
    for (const auto &[_, Site] : Loads)
      if (auto E = Site.Expr.lock();
          E && E->Kind == ExprKind::Load &&
          E->MemoryOrdering == NdMemoryOrdering::None)
        bind(E->Operands[0], E->Type, Site.Offset, true, Saved);
    walkStmts(Function.Body, [&](HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Val &&
          S.Val->Kind == ExprKind::Load &&
          S.Val->Operands[0]->Kind == ExprKind::BinOp &&
          S.Val->Operands[0]->SourcePointerType)
        S.KeepsName = true;
      if (S.Kind == StmtKind::Store && S.StoreVal &&
          S.MemoryOrdering == NdMemoryOrdering::None)
        bind(S.StoreAddr, S.StoreVal->Type, WasmLayout::codeOffset(S.Addr),
             false, Saved, &S);
    });
    Saved.removeDead(Function);
  }
};

Names nameModule(const wasm::Module &M) {
  Names N;
  llvm::StringSet<> Used;
  const auto Unique = [&](std::string Name, llvm::StringRef Kind,
                          uint32_t Index) {
    if (!Used.insert(Name).second) {
      Name += "_" + Kind.str() + std::to_string(Index);
      Used.insert(Name);
    }
    return Name;
  };
  std::map<uint32_t, std::string> Exported, ExportedGlobals, ExportedTables;
  for (const wasm::Export &E : M.Exports) {
    if (E.Kind == ExternalKind::Function)
      Exported.emplace(E.Index, E.Name);
    else if (E.Kind == ExternalKind::Global)
      ExportedGlobals.emplace(E.Index, E.Name);
    else if (E.Kind == ExternalKind::Table)
      ExportedTables.emplace(E.Index, E.Name);
  }
  // The C library routines the lowering calls take their own names first;
  // a function of the module that shares one steps aside.
  const auto Reserve = [&](WasmLayout::Helper H) {
    Used.insert(WasmLayout::helperName(H));
    N.Functions.emplace(WasmLayout::helperAddress(H),
                        WasmLayout::helperName(H));
  };
  Reserve(WasmLayout::Helper::MemoryCopy);
  Reserve(WasmLayout::Helper::MemoryFill);
  for (auto H : WasmLayout::ExceptionHelpers)
    Reserve(H);
  for (uint32_t F = 0; F < M.functionCount(); ++F) {
    std::string Name;
    const wasm::Import *Imported = M.importedFunction(F);
    if (const auto It = M.FunctionNames.find(F); It != M.FunctionNames.end())
      Name = It->second;
    else if (const auto It = Exported.find(F); It != Exported.end())
      Name = It->second;
    else if (Imported)
      Name = Imported->Module == "env"
                 ? Imported->Name
                 : Imported->Module + "_" + Imported->Name;
    else
      Name = "func" + std::to_string(F);
    // An import is the host's function of its WebAssembly type, not the C
    // library routine it may share a name with (`env.puts` takes an i32):
    // its module names it apart.
    if (Imported && libc::isKnownFunction(identifier(Name)))
      Name = Imported->Module + "_" + Name;
    const va_t Entry = WasmLayout::functionAddress(M, F);
    const auto &Spelling =
        N.Functions.emplace(Entry, Unique(identifier(Name), "func", F))
            .first->second;
    // When only a caller is emitted, HighC has no definition to distinguish
    // this function from a same-named C library declaration.
    if (!Imported && libc::isKnownFunction(Spelling))
      N.Labels.emplace(Entry, Spelling);
  }
  for (uint32_t G = 0; G < M.globalCount(); ++G) {
    std::string Name = "global" + std::to_string(G);
    if (const auto It = ExportedGlobals.find(G); It != ExportedGlobals.end())
      Name = It->second;
    else {
      uint32_t Seen = 0;
      for (const wasm::Import &I : M.Imports)
        if (I.Kind == ExternalKind::Global && Seen++ == G)
          Name = I.Name;
    }
    N.Globals.push_back(Unique(identifier(Name), "global", G));
  }
  const uint32_t Tables = M.ImportedTables + uint32_t(M.Tables.size());
  for (uint32_t T = 0; T < Tables; ++T) {
    std::string Name = "table" + std::to_string(T);
    if (const auto It = ExportedTables.find(T); It != ExportedTables.end())
      Name = It->second;
    else {
      uint32_t Seen = 0;
      for (const wasm::Import &I : M.Imports)
        if (I.Kind == ExternalKind::Table && Seen++ == T)
          Name = I.Name;
    }
    N.Tables.push_back(Unique(identifier(Name), "table", T));
  }
  // Allocate after the module's names so a pre-existing wasm_free, for
  // example, keeps its own identifier regardless of selection order.
  for (const auto &[Entry, Label] : N.Labels) {
    const auto Stem = "wasm_" + Label;
    auto Alias = Stem;
    for (unsigned Suffix = 2; !Used.insert(Alias).second; ++Suffix)
      Alias = Stem + "_" + std::to_string(Suffix);
    N.Functions.at(Entry) = std::move(Alias);
  }
  return N;
}

/// The carrier's image of \p M: its linear memory's active data, its
/// globals and the symbols the C writer names them by.
BinaryImage imageOf(const wasm::Module &M, llvm::ArrayRef<uint8_t> File,
                    const Names &N) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Format = BinaryFormat::ELF;
  Img.Bits = Bitness::Bits64;
  const auto Map = [&](llvm::StringRef Name, va_t VA,
                       std::vector<uint8_t> Bytes) {
    const auto Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Segment S;
    S.Name = Name.str();
    S.VA = VA;
    S.Size = Bytes.size();
    S.FileSz = Bytes.size();
    S.Flags = Flags;
    S.Data = Bytes;
    Img.Segments.push_back(std::move(S));
    Section C;
    C.Name = Name.str();
    C.SegmentName = Name.str();
    C.VA = VA;
    C.Size = Bytes.size();
    C.FileSz = Bytes.size();
    C.Flags = Flags;
    C.Data = std::move(Bytes);
    Img.Sections.push_back(std::move(C));
  };
  // Memory 0 as instantiation leaves it, each run a section: the active
  // segments' bytes, later segments over earlier ones. A memory the module
  // defines starts zero, so from its first segment to the end of its first
  // pages it is zeros under them (its static storage, `.bss`); an imported
  // memory's other bytes are the host's, which no bytes claim.
  const auto Placed = [](const DataSegment &D) {
    return D.Active && D.Memory == 0 &&
           D.Offset.What == ConstantExpr::Kind::Number && D.Size &&
           D.Size <= UINT64_MAX - D.Offset.Value;
  };
  std::vector<std::pair<uint64_t, uint64_t>> Covered;
  for (const DataSegment &D : M.Data)
    if (Placed(D))
      Covered.emplace_back(D.Offset.Value, D.Offset.Value + D.Size);
  llvm::sort(Covered);
  if (!M.ImportedMemories && !M.Memories.empty() && !M.Memories.front().Is64) {
    const uint64_t First = 0;
    const uint64_t Pages = M.Memories.front().Min * kWasmPageBytes;
    const uint64_t End =
        std::min(Pages, First + limits::pipeline::kMaxWasmMappedDataBytes);
    if (First < End)
      Covered.emplace_back(First, End);
    llvm::sort(Covered);
  }
  std::vector<std::pair<uint64_t, uint64_t>> Runs;
  for (const auto &[Low, High] : Covered)
    if (!Runs.empty() && Low <= Runs.back().second)
      Runs.back().second = std::max(Runs.back().second, High);
    else
      Runs.emplace_back(Low, High);
  // The runs that fit the mapped bytes, in address order; each segment, in
  // the module's order, goes into its run.
  std::vector<std::vector<uint8_t>> Bytes(Runs.size());
  uint64_t Mapped = 0;
  for (size_t K = 0; K < Runs.size(); ++K) {
    const uint64_t Size = Runs[K].second - Runs[K].first;
    if (Size > limits::pipeline::kMaxWasmMappedDataBytes - Mapped)
      break;
    Mapped += Size;
    Bytes[K].resize(Size);
  }
  for (const DataSegment &D : M.Data) {
    if (!Placed(D))
      continue;
    const size_t K =
        size_t(llvm::upper_bound(Runs,
                                 std::make_pair(D.Offset.Value, UINT64_MAX)) -
               Runs.begin()) -
        1;
    if (!Bytes[K].empty())
      std::copy_n(File.begin() + D.FileOffset, D.Size,
                  Bytes[K].begin() + (D.Offset.Value - Runs[K].first));
  }
  for (size_t K = 0; K < Runs.size(); ++K)
    if (!Bytes[K].empty())
      Map(".data", Runs[K].first, std::move(Bytes[K]));
  // The initial numbers of the globals the module gives one, each run of
  // them a section. An imported global's, or one a global's import sets,
  // the module does not know: no bytes claim it.
  for (uint32_t G = M.ImportedGlobals; G < M.globalCount();) {
    const auto Known = [&](uint32_t Global) {
      return M.Globals[Global - M.ImportedGlobals].Init.What ==
             ConstantExpr::Kind::Number;
    };
    if (!Known(G)) {
      ++G;
      continue;
    }
    const uint32_t First = G;
    std::vector<uint8_t> Run;
    for (; G < M.globalCount() && Known(G); ++G)
      for (unsigned B = 0; B < 8; ++B)
        Run.push_back(
            uint8_t(M.Globals[G - M.ImportedGlobals].Init.Value >> (8 * B)));
    Map(".globals", WasmLayout::globalAddress(First), std::move(Run));
  }
  // An imported global is another module's storage, as a relocatable
  // object's undefined data symbol is.
  uint32_t Imported = 0;
  for (const wasm::Import &I : M.Imports) {
    if (I.Kind != ExternalKind::Global)
      continue;
    const uint32_t G = Imported++;
    if (wasm::isNumberType(I.Global.Type))
      Img.ObjectExternDataSymbols.emplace(
          WasmLayout::globalAddress(G),
          BinaryImage::ObjectExternData{N.Globals[G],
                                        wasm::numberTypeBytes(I.Global.Type)});
  }
  for (uint32_t G = 0; G < M.globalCount(); ++G)
    Img.addSymbol(N.Globals[G], WasmLayout::globalAddress(G), 8, false);
  // Memory 0's size in pages: its minimum to start with, or, imported,
  // another module's storage.
  if (M.memory(0)) {
    std::string Pages = "memory0_pages";
    for (const wasm::Export &E : M.Exports)
      if (E.Kind == ExternalKind::Memory && E.Index == 0)
        Pages = identifier(E.Name) + "_pages";
    const va_t Address = WasmLayout::memoryPagesAddress(0);
    if (M.ImportedMemories) {
      for (const wasm::Import &I : M.Imports)
        if (I.Kind == ExternalKind::Memory) {
          Pages = identifier(I.Name) + "_pages";
          break;
        }
      Img.ObjectExternDataSymbols.emplace(
          Address, BinaryImage::ObjectExternData{Pages, 4});
    } else {
      std::vector<uint8_t> Count(4);
      for (unsigned B = 0; B < 4; ++B)
        Count[B] = uint8_t(M.Memories.front().Min >> (8 * B));
      Map(".memory", Address, std::move(Count));
      Img.addSymbol(Pages, Address, 4, false);
    }
  }
  // Each table's slots, their type identities and its size. An imported
  // table is another module's storage; a defined one starts as its active
  // element segments with constant offsets fill it. One a segment fills at
  // an offset the module does not state has no value in the C.
  for (uint32_t T = 0; T < N.Tables.size(); ++T) {
    const wasm::TableType *Table = M.table(T);
    const std::string Slots = N.Tables[T], Types = Slots + "_types",
                      Size = Slots + "_size";
    const uint64_t Elements = Table->Size.Min;
    const auto Extern = [&](llvm::StringRef Name, va_t Address,
                            uint64_t Bytes) {
      Img.ObjectExternDataSymbols.emplace(
          Address, BinaryImage::ObjectExternData{Name.str(), Bytes});
    };
    if (T < M.ImportedTables) {
      Extern(Slots, WasmLayout::tableAddress(T), 8 * Elements);
      Extern(Types, WasmLayout::tableTypesAddress(T), 4 * Elements);
      Extern(Size, WasmLayout::tableSizeAddress(T), 4);
      continue;
    }
    if (Table->Element != wasm::ValueType::FuncRef ||
        Elements > limits::pipeline::kMaxWasmMappedTableElements)
      continue;
    std::vector<std::optional<uint32_t>> Held(Elements);
    bool Known = true;
    for (const wasm::ElementSegment &E : M.Elements) {
      if (E.Placement != wasm::ElementSegment::Mode::Active || E.Table != T)
        continue;
      if (E.Offset.What != ConstantExpr::Kind::Number ||
          E.Offset.Value > Elements ||
          E.Functions.size() > Elements - E.Offset.Value) {
        Known = false;
        break;
      }
      std::copy(E.Functions.begin(), E.Functions.end(),
                Held.begin() + E.Offset.Value);
    }
    if (!Known)
      continue;
    std::vector<uint8_t> Words(8 * Elements), Identities(4 * Elements);
    for (uint64_t K = 0; K < Elements; ++K) {
      uint32_t Identity = WasmLayout::NullType;
      if (Held[K]) {
        const va_t Function = WasmLayout::functionAddress(M, *Held[K]);
        for (unsigned B = 0; B < 8; ++B)
          Words[8 * K + B] = uint8_t(Function >> (8 * B));
        Img.CodePtrRelocSlots.insert(WasmLayout::tableAddress(T) + 8 * K);
        Identity = M.TypeIdentities[*M.functionTypeIndex(*Held[K])];
      }
      for (unsigned B = 0; B < 4; ++B)
        Identities[4 * K + B] = uint8_t(Identity >> (8 * B));
    }
    std::vector<uint8_t> Count(4);
    for (unsigned B = 0; B < 4; ++B)
      Count[B] = uint8_t(Elements >> (8 * B));
    if (Elements) {
      Map(".table", WasmLayout::tableAddress(T), std::move(Words));
      Map(".table", WasmLayout::tableTypesAddress(T), std::move(Identities));
      Img.addSymbol(Slots, WasmLayout::tableAddress(T), 8 * Elements, false);
      Img.addSymbol(Types, WasmLayout::tableTypesAddress(T), 4 * Elements,
                    false);
    }
    Map(".table", WasmLayout::tableSizeAddress(T), std::move(Count));
    Img.addSymbol(Size, WasmLayout::tableSizeAddress(T), 4, false);
  }
  // The C library routines the lowering calls are the library's, not the
  // image's: only the module's own functions are its symbols.
  for (const auto &[Address, Name] : N.Functions)
    if (Address < WasmLayout::HelperBase)
      Img.addSymbol(Name, Address, 0, true);
  return Img;
}

// A protected call needs a token-returning path through each selected callee.
// Expand indirect edges by original signature, never by an initial table slot.
llvm::Expected<wasm::ExceptionFlow>
exceptionFlow(const wasm::Module &M, llvm::ArrayRef<uint8_t> File,
              const std::set<uint32_t> &Selected,
              const WasmRecoveryOptions &Options, VMInstructionBudget *Budget) {
  struct Edge {
    bool Indirect;
    uint32_t Id;
  };
  std::map<uint32_t, std::vector<Edge>> Calls;
  std::map<uint32_t, std::vector<uint32_t>> ByType;
  std::vector<Edge> Pending;
  wasm::ExceptionFlow Flow;
  if (M.TagTypes.empty() && !M.ImportedFunctions && !M.ImportedTables)
    return Flow;
  for (uint32_t F = M.ImportedFunctions; F < M.functionCount(); ++F) {
    if (!Selected.empty() && !Selected.count(F))
      continue;
    if (Options.Cancelled && Options.Cancelled())
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "WebAssembly module: recovery cancelled");
    const auto &Def = M.Functions[F - M.ImportedFunctions];
    ByType[M.TypeIdentities[Def.TypeIndex]].push_back(F);
    // Discard each decoded body after recording its edges. Bytes can rule
    // out a call but cannot identify one, since immediates may contain 0x10.
    const auto Bytes = File.slice(Def.BodyOffset, Def.BodySize);
    if (!llvm::is_contained(Bytes, 0x10) && !llvm::is_contained(Bytes, 0x11))
      continue;
    auto Code = wasm::readFunctionCode(M, File, F, Budget);
    if (!Code) {
      if (Budget && Budget->Exceeded)
        return Code.takeError();
      llvm::consumeError(Code.takeError()); // The normal pass reports refusals.
      continue;
    }
    uint32_t ProtectedUntil = 0;
    for (size_t J = 1; J < Code->Instructions.size(); ++J) {
      const auto &I = Code->Instructions[J];
      if (I.Code == 0x06) {
        ProtectedUntil = std::max(
            ProtectedUntil, I.Targets.empty() ? I.End : I.Targets.front());
        continue;
      }
      if (I.Dead || (I.Code != 0x10 && I.Code != 0x11))
        continue;
      const Edge E{I.Code == 0x11,
                   I.Code == 0x11 ? M.TypeIdentities[I.Index] : I.Index};
      Calls[F].push_back(E);
      if (J < ProtectedUntil)
        Pending.push_back(E);
    }
  }
  std::set<uint32_t> Expanded;
  while (!Pending.empty()) {
    const auto [Indirect, Id] = Pending.back();
    Pending.pop_back();
    if (Indirect) {
      if (Expanded.insert(Id).second)
        for (auto F : ByType[Id])
          Pending.push_back({false, F});
      continue;
    }
    if (Id < M.ImportedFunctions ||
        (!Selected.empty() && !Selected.count(Id)) ||
        !Flow.Relays.insert(Id).second)
      continue;
    Flow.RelayTypes.insert(
        M.TypeIdentities[M.Functions[Id - M.ImportedFunctions].TypeIndex]);
    if (auto It = Calls.find(Id); It != Calls.end())
      Pending.insert(Pending.end(), It->second.begin(), It->second.end());
  }
  return Flow;
}

llvm::Expected<WasmRecoveryResult>
recover(llvm::ArrayRef<uint8_t> File, const WasmRecoveryOptions &Options,
        const VMDocumentView<wasm::FunctionCode> *View) {
  const auto Cancelled = [&] {
    return Options.Cancelled && Options.Cancelled();
  };
  const auto CancelledError = [] {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: recovery cancelled");
  };
  auto M = wasm::parseModule(File);
  if (!M)
    return M.takeError();
  if (View)
    if (auto E = View->Begin(M->Functions.size()))
      return std::move(E);
  std::set<uint32_t> Selected(Options.Functions.begin(),
                              Options.Functions.end());
  for (const uint32_t F : Selected)
    if (F < M->ImportedFunctions || F >= M->functionCount())
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "WebAssembly module: it defines no function %u", F);
  const Names N = nameModule(*M);
  if (!Options.Named.empty()) {
    std::map<llvm::StringRef, uint32_t> Defined;
    for (uint32_t F = M->ImportedFunctions; F < M->functionCount(); ++F)
      Defined.emplace(N.label(WasmLayout::functionAddress(*M, F)), F);
    for (const std::string &Name : Options.Named) {
      const auto It = Defined.find(Name);
      if (It == Defined.end())
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "WebAssembly module: it defines no function named '%s'",
            Name.c_str());
      Selected.insert(It->second);
    }
  }
  if (!Options.ReadCode) {
    WasmRecoveryResult Listed;
    for (uint32_t F = M->ImportedFunctions; F < M->functionCount(); ++F) {
      const wasm::Function &Body = M->Functions[F - M->ImportedFunctions];
      WasmRecoveredFunction Named;
      Named.Index = F;
      Named.CodeOffset = Body.CodeOffset;
      Named.BodySize = Body.BodySize;
      Named.Entry = WasmLayout::functionAddress(*M, F);
      Named.Name = N.label(Named.Entry);
      Named.Selected = false;
      Listed.Functions.push_back(std::move(Named));
    }
    return std::move(Listed);
  }
  // Every function's signature, which a call to it binds by.
  std::map<va_t, SourceFunctionTypeHint> Hints;
  for (uint32_t F = 0; F < M->functionCount(); ++F) {
    auto ABI = wasm::carrierSignature(*M->functionType(F));
    if (!ABI) {
      llvm::consumeError(ABI.takeError());
      continue;
    }
    Hints.emplace(WasmLayout::functionAddress(*M, F), std::move(*ABI));
  }
  using Helper = WasmLayout::Helper;
  using VT = wasm::ValueType;
  for (auto H : WasmLayout::ExceptionHelpers) {
    wasm::FunctionType Type;
    if (H == Helper::TakeException)
      Type.Results = {VT::I64};
    else if (H == Helper::Resume || H == Helper::Publish)
      Type.Params = {VT::I64};
    else if (H == Helper::NewException) {
      Type.Params = {VT::I32};
      Type.Results = {VT::I64};
    } else if (H == Helper::SetPayloadBits)
      Type.Params = {VT::I64, VT::I32, VT::I64};
    else {
      Type.Params = {VT::I64, VT::I32};
      Type.Results = {H == Helper::PayloadF64   ? VT::F64
                      : H == Helper::PayloadF32 ? VT::F32
                      : H == Helper::PayloadI64 ? VT::I64
                                                : VT::I32};
    }
    auto ABI = wasm::carrierSignature(Type);
    if (!ABI)
      return ABI.takeError();
    Hints.emplace(WasmLayout::helperAddress(H), std::move(*ABI));
  }
  auto ScanBudget = View ? std::optional(View->Budget) : std::nullopt;
  auto Flow = exceptionFlow(*M, File, Selected, Options,
                            ScanBudget ? &*ScanBudget : nullptr);
  if (!Flow) {
    if (View && ScanBudget->Exceeded)
      View->Budget.Exceeded = true;
    return Flow.takeError();
  }
  const BinaryImage Img = imageOf(*M, File, N);
  WasmRecoveryResult Result;
  std::vector<HighFunc> Functions;
  bool UsesExceptionCarrier = false;
  FieldDefinitions Definitions;
  FieldViews::Bindings Bindings;
  std::map<uint32_t, FieldViews> Views;
  std::set<uint32_t> UnresolvedCallers;
  std::vector<uint32_t> BodyIndices;
  if (Options.InferFields) {
    for (const auto &[_, Name] : N.Functions)
      Definitions.Reserved.insert(Name);
    for (const auto &Name : N.Globals)
      Definitions.Reserved.insert(Name);
    for (const auto &Name : N.Tables)
      Definitions.Reserved.insert(Name);
  }
  for (uint32_t F = M->ImportedFunctions; F < M->functionCount(); ++F) {
    WasmRecoveredFunction Recovered;
    Recovered.Index = F;
    Recovered.CodeOffset = M->Functions[F - M->ImportedFunctions].CodeOffset;
    Recovered.BodySize = M->Functions[F - M->ImportedFunctions].BodySize;
    Recovered.Entry = WasmLayout::functionAddress(*M, F);
    Recovered.Name = N.label(Recovered.Entry);
    if (!Selected.empty() && !Selected.count(F)) {
      Recovered.Selected = false;
      Result.Functions.push_back(Recovered);
      continue;
    }
    if (Cancelled())
      return CancelledError();
    const auto Refuse = [&](llvm::Error E) {
      Recovered.Refusal = llvm::toString(std::move(E));
      Result.Functions.push_back(Recovered);
    };
    const auto RefuseSignature = [&] {
      auto ABI = wasm::carrierSignature(*M->functionType(F));
      Refuse(ABI ? llvm::createStringError(llvm::inconvertibleErrorCode(),
                                           "its signature has no carrier")
                 : ABI.takeError());
    };
    // The document can still list code whose signature has no carrier.
    const bool HasSignature = Hints.count(Recovered.Entry);
    if (!HasSignature && !View) {
      RefuseSignature();
      continue;
    }
    auto Code =
        wasm::readFunctionCode(*M, File, F, View ? &View->Budget : nullptr);
    if (!Code) {
      if (View && View->Budget.Exceeded)
        return Code.takeError();
      Refuse(Code.takeError());
      continue;
    }
    if (View)
      View->Decoded(*Code);
    if (!HasSignature) {
      RefuseSignature();
      continue;
    }
    auto Low = wasm::lowerFunction(*M, *Code, *Flow);
    if (!Low) {
      Refuse(Low.takeError());
      continue;
    }
    Low->Name = N.Functions.at(Recovered.Entry);
    // Each indirect call binds by the type its instruction names.
    std::map<uint64_t, uint32_t> IndirectTypes;
    for (const wasm::Instruction &I : Code->Instructions)
      if (I.Code == 0x11 && !I.Dead)
        IndirectTypes.emplace(I.Offset, I.Index);
    std::map<SourceCallOccurrenceKey, SourceCallTypeHint> Sites;
    for (const LowBlock &Block : Low->Blocks)
      for (const LowOp &Op : Block.Ops) {
        if (Op.Opcode == NdOp::CALL &&
            (Op.Inputs[0].Offset ==
                 WasmLayout::helperAddress(Helper::TakeException) ||
             Op.Inputs[0].Offset ==
                 WasmLayout::helperAddress(Helper::NewException)))
          UsesExceptionCarrier = true;
        if (Op.Opcode != NdOp::INDIR_CALL)
          continue;
        const auto Site = sourceCallOccurrenceKey(Op, Arch::AArch64);
        const auto Type = IndirectTypes.find(WasmLayout::codeOffset(Op.Addr));
        if (!Site || Type == IndirectTypes.end())
          continue;
        auto ABI = wasm::carrierSignature(M->Types[Type->second]);
        if (!ABI) {
          llvm::consumeError(ABI.takeError());
          continue;
        }
        SourceCallTypeHint Hint;
        Hint.CallKind = SourceCallTypeHint::Kind::Analyst;
        Hint.AnalystSite = *Site;
        Hint.Signature = std::move(*ABI);
        Sites.emplace(*Site, std::move(Hint));
      }
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&Hints);
    Converter.setSourceCalleeTypeHints(&Hints);
    Converter.setSourceCallSiteHints(&Sites);
    auto Med = Converter.convert(*Low, Arch::AArch64);
    Med.SourceTypeHint = Hints.at(Low->Entry);
    inferMedTypes(Med, Arch::AArch64);
    recoverCallAbi(Med, Arch::AArch64, N.Functions);
    // The resume boundary has no successor. Carry that fact into the
    // source declaration as well, so compiled C cannot fall through it.
    for (auto &Block : Med.Blocks)
      for (auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.DoesNotReturn && Op.NumInputs &&
            Op.Inputs[0].isConst() &&
            Op.Inputs[0].ConstVal ==
                WasmLayout::helperAddress(Helper::Resume) &&
            Op.SourceCallHint && !Op.SourceCallHint->DoesNotReturn) {
          auto Hint = std::make_shared<SourceCallTypeHint>(*Op.SourceCallHint);
          Hint->DoesNotReturn = true;
          Op.SourceCallHint = std::move(Hint);
        }
    MedToHighConverter High;
    High.setFuncNames(&N.Functions);

    if (View)
      observeVMFunction(High, Med.Entry, View->Observations);
    else if (Options.InferFields &&
             llvm::any_of(Code->Instructions, [](const auto &I) {
               return I.AccessBytes != 0 || I.Code == 0x10;
             })) {
      auto &Fields = Views[F];
      auto Evidence = wasm::traceValues(
          *M, File, F, limits::pipeline::kWasmFieldCallDepth,
          [&](const auto &Event) {
            if (Event.What == wasm::FlowEvent::Argument &&
                (Event.Op.Code != 0x10 || !Event.Via.empty() ||
                 Event.Op.Index < M->ImportedFunctions ||
                 (!Selected.empty() && !Selected.count(Event.Op.Index))))
              return;
            Fields.observe(Event, Bindings);
          },
          Cancelled);
      if (!Evidence) {
        if (Cancelled())
          return CancelledError();
        llvm::consumeError(Evidence.takeError());
        Views.erase(F);
        for (const auto &I : Code->Instructions)
          if (I.Code == 0x10)
            UnresolvedCallers.insert(I.Index);
      } else if (!Fields.Sites.empty())
        Fields.track(High);
    }
    Functions.push_back(High.convert(Med, Arch::AArch64));
    if (Options.InferFields)
      BodyIndices.push_back(F);
    Result.Functions.push_back(Recovered);
  }
  if (Cancelled())
    return CancelledError();
  for (auto &[F, Fields] : Views)
    if (!UnresolvedCallers.count(F))
      Fields.associate(F, Bindings, Views);
  for (auto &[F, Fields] : Views)
    Fields.finish(F, Definitions);
  for (size_t J = 0; J < BodyIndices.size(); ++J) {
    if (Cancelled())
      return CancelledError();
    const auto It = Views.find(BodyIndices[J]);
    if (It == Views.end() || It->second.Sites.empty())
      continue;
    It->second.apply(Functions[J]);
    nameRepeatedRecordViews(Functions[J]);
  }
  CEmitterOptions Emit;
  Emit.TheArch = Arch::AArch64;
  Emit.Format = BinaryFormat::ELF;
  Emit.Image = &Img;
  if (View)
    Emit.SourceMap = &View->Sources;
  // The module is one program: a main C rejects steps aside. The carrier's
  // machine is not the program's.
  Emit.WholeProgram = true;
  Emit.PortableCarrier = true;
  if (!Definitions.Issued.empty())
    Emit.RecordDefinitions = [&](const auto &Types) {
      return Definitions.render(Types);
    };
  llvm::raw_string_ostream OS(Result.Source);
  if (UsesExceptionCarrier)
    OS << "/* WASM exception analysis ABI: new_exception creates a token, "
          "set_payload_bits stores each scalar.\n"
          "   publish returns it to the caller. take_exception consumes it "
          "before the result is used (0 on success).\n"
          "   Resume propagates an uncaught exception to the host. Traps never "
          "return. */\n";
  if (!HighCEmitter().emit(Functions, OS, Emit))
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: C emission failed");
  OS.flush();
  if (View) {
    // Keep the C identifiers through emission. A document identifies each
    // definition by module index, so its label need not be a C identifier
    // or unique. Prefer the name section over the first nonempty export.
    const auto Label = [&](uint32_t Index, const std::string &Name) {
      if (Index >= M->ImportedFunctions && !Name.empty())
        Result.Functions[Index - M->ImportedFunctions].Name = Name;
    };
    for (const auto &E : llvm::reverse(M->Exports))
      if (E.Kind == ExternalKind::Function)
        Label(E.Index, E.Name);
    for (const auto &[Index, Name] : M->FunctionNames)
      Label(Index, Name);
  }
  return std::move(Result);
}

} // namespace

llvm::Expected<WasmRecoveryResult>
recoverWasmSource(llvm::ArrayRef<uint8_t> File,
                  const WasmRecoveryOptions &Options) {
  return recover(File, Options, nullptr);
}

llvm::Expected<WasmRecoveryResult>
recoverWasmDocument(llvm::ArrayRef<uint8_t> File,
                    const VMDocumentView<wasm::FunctionCode> &View) {
  WasmRecoveryOptions Options;
  Options.Cancelled = View.Cancelled;
  return recover(File, Options, &View);
}

} // namespace neverd
