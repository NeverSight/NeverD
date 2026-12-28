//===- HighCFrameStorage.cpp - Layout of a function's frame bytes ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A frame whose address leaves its function prints as one object, because the
/// bytes around that address belong to it. The return address, the registers a
/// prologue saves and the arguments of calls do not: the C compiler lays those
/// out again. The storage leaves them out where the frame's regions say what
/// lies between them (FrameRegion), and a region no address leaves is not in
/// it at all.
///
//===----------------------------------------------------------------------===//

#include "HighCWriter.h"

#include "neverd/backend/Limits.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <set>
#include <string>
#include <tuple>

namespace neverd {

std::optional<uint64_t> HighCWriter::frameStorageOffset(int64_t Disp) const {
  if (CompactStorage)
    return CompactStorage->offsetOf(Disp);
  return static_cast<uint64_t>(Disp) - static_cast<uint64_t>(FrameRecordStart);
}

void HighCWriter::splitFrameStorage(llvm::ArrayRef<FrameRegion> Regions,
                                    llvm::ArrayRef<uint64_t> Alignments,
                                    uint64_t FrameBaseOffset, bool NamesBase) {
  std::vector<FramePiece> Pieces;
  for (size_t I = 0; I < Regions.size(); ++I) {
    const FrameRegion &Region = Regions[I];
    if (Alignments[I]) {
      Pieces.push_back({Region, Alignments[I]});
      continue;
    }
    for (auto Member = FrameRecordMembers.lower_bound(Region.Begin);
         Member != FrameRecordMembers.end() && Member->first < Region.End;
         ++Member)
      Member->second.Alone = true;
  }
  CompactStorage =
      layOutFrameStorage(std::move(Pieces), FrameBaseOffset, NamesBase);
}

void HighCWriter::writeFrameRecord(llvm::StringRef Tag,
                                   llvm::ArrayRef<FramePiece> Pieces,
                                   uint64_t Size, uint64_t Alignment) {
  std::set<std::string> Names;
  for (const auto &Entry : FrameRecordMembers)
    Names.insert(Entry.second.Name);
  const auto Place = [&](const FramePiece &Piece, uint64_t At) {
    return Piece.Region.Begin + static_cast<int64_t>(At - Piece.Offset);
  };
  // The first piece that ends behind the byte at \p At.
  const auto Holding = [&](uint64_t At) {
    return llvm::find_if(Pieces, [&](const FramePiece &Piece) {
      return At < Piece.Offset + Piece.size();
    });
  };
  CFrameRecordMembers Record(
      Opts.TheArch, Opts.Format, std::move(Names),
      [&](uint64_t At, uint64_t End) -> CFrameBytes {
        const auto Piece = Holding(At);
        if (Piece == Pieces.end())
          return {false, false, End};
        if (At < Piece->Offset)
          return {false, false, std::min(End, Piece->Offset)};
        const int64_t Disp = Place(*Piece, At);
        const int64_t Past =
            std::min(Disp + static_cast<int64_t>(End - At), Piece->Region.End);
        auto [Used, Until] = FrameReadBytes.from(Disp, Past);
        bool Reached = false;
        if (!Used)
          std::tie(Reached, Until) = FrameReachedBytes.from(Disp, Until);
        return {Used, Reached, At + static_cast<uint64_t>(Until - Disp)};
      },
      [&](uint64_t At) { return frameSlotName(Place(*Holding(At), At)); });
  for (const FramePiece &Piece : Pieces)
    for (auto Entry = FrameRecordMembers.lower_bound(Piece.Region.Begin);
         Entry != FrameRecordMembers.end() && Entry->first < Piece.Region.End;
         ++Entry) {
      const auto &[Disp, Member] = *Entry;
      Record.add(Piece.Offset +
                     static_cast<uint64_t>(Disp - Piece.Region.Begin),
                 Member.Type, Member.Size,
                 Member.Type ? declarationToC(Member.Type, Member.Name)
                             : "uint8_t " + Member.Name + "[" +
                                   std::to_string(Member.Size) + "]");
    }
  Record.finish(Size);
  emitIndent(1);
  OS << Record.alignedTo(Alignment) << Tag << " {\n"
     << Record.text(std::string(4 * 2, ' '));
  emitIndent(1);
  OS << "}";
}

std::string
HighCWriter::writeSplitFrameStorage(const HighFunc &Func,
                                    const std::string &FrameBaseInit) {
  const int64_t Residue = static_cast<int64_t>(
      syntheticEntryStackResidue(Opts.TheArch, Opts.Format, Func.EntryKind));
  for (const auto &[Disp, Member] : FrameRecordMembers) {
    if (!Member.Alone)
      continue;
    DeferredDecl Decl;
    // An access of the storage's alignment relies on it.
    if (Member.Size >= kSyntheticStackAlignment &&
        (Disp + Residue) % kSyntheticStackAlignment == 0)
      Decl.Text = "_Alignas(" + std::to_string(kSyntheticStackAlignment) +
                  ") " +
                  (Member.Type ? declarationToC(Member.Type, Member.Name)
                               : "uint8_t " + Member.Name + "[" +
                                     std::to_string(Member.Size) + "]");
    else if (Member.Type)
      Decl.Type = Member.Type;
    else
      Decl.Text =
          "uint8_t " + Member.Name + "[" + std::to_string(Member.Size) + "]";
    if (Member.Type && Member.Type->Kind == NdTypeKind::Int &&
        !Member.Type->IsEnum)
      DeclaredCTypes.emplace(Member.Name, Member.Type);
    DeferredDecls.emplace(Member.Name, std::move(Decl));
  }

  const std::string Storage = kFrameStorageName.str();
  // The architectural value is formed in integer space: the entry stack
  // pointer may lie outside what the storage holds.
  const int64_t Place = CompactStorage->EntryPlace;
  const std::string Entry =
      !Place ? ""
             : (Place < 0 ? " - " : " + ") +
                   std::to_string(Place < 0 ? 0 - static_cast<uint64_t>(Place)
                                            : static_cast<uint64_t>(Place));
  // Nothing lives in it. An address the function only reads as a number still
  // differs from every other activation's.
  if (CompactStorage->Pieces.empty())
    return CompactStorage->Size
               ? "_Alignas(" + std::to_string(CompactStorage->Alignment) +
                     ") uint8_t " + Storage + "[" +
                     std::to_string(CompactStorage->Size) + "];\n" +
                     FrameBaseInit + Storage + Entry
               : "";
  writeFrameRecord("struct frame_" + llvm::utohexstr(Func.Entry),
                   CompactStorage->Pieces, CompactStorage->Size,
                   CompactStorage->Alignment);
  OS << " " << Storage << ";\n";
  return FrameBaseInit + "&" + Storage + Entry;
}

} // namespace neverd
