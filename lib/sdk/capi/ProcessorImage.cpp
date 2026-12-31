//===- ProcessorImage.cpp - Processor plugin images ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ProcessorImage.h"

#include "SessionImpl.h"

#include "neverd/pipeline/BytecodeRecovery.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <set>
#include <utility>

namespace neverd::sdk {
namespace {

llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, Message);
}

std::optional<va_t> address(const llvm::json::Object &Object,
                            llvm::StringRef Field) {
  const auto *Value = Object.get(Field);
  return Value ? Value->getAsUINT64() : std::nullopt;
}

llvm::Error mapFunctions(const llvm::json::Object &Description,
                         BinaryImage &Image, ProcessorImage &Processor) {
  const auto *Functions = Description.getArray("functions");
  if (!Functions || Functions->empty() ||
      Functions->size() >
          limits::pipeline::kBytecodeRecoveryRecoverBytecodeRangesSizeLimit)
    return invalid("invalid processor function table");
  const va_t End = Image.Base + Image.Segments.front().Size;
  std::set<llvm::StringRef> Names;
  for (const auto &Item : *Functions) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return invalid("expected a processor function");
    const auto Start = address(*Row, "entry");
    const auto Stop = address(*Row, "end");
    const auto Name = Row->getString("name");
    if (!Start || !Stop || *Start < Image.Base || *Start >= *Stop ||
        *Stop > End || !Name || Name->empty() || Name->contains('\0') ||
        !Names.insert(*Name).second ||
        !Processor.Ranges.emplace(*Start, *Stop).second)
      return invalid("invalid or duplicate processor function");
    Image.addSymbol(*Name, *Start, *Stop - *Start, true);
  }
  va_t Previous = Image.Base;
  for (const auto &[Start, Stop] : Processor.Ranges) {
    if (Start < Previous)
      return invalid("overlapping processor function declarations");
    Previous = Stop;
  }
  if (!Processor.Ranges.contains(Image.Entry))
    return invalid("processor entry is not a declared function");
  if (const auto *Labels = Description.getObject("labels"))
    for (const auto &[Key, Value] : *Labels) {
      va_t PC;
      const auto Name = Value.getAsString();
      if (llvm::StringRef(Key).getAsInteger(0, PC) || PC < Image.Base ||
          PC >= End || !Name || Name->empty() || Name->contains('\0'))
        return invalid("invalid processor label");
      if (!Processor.Ranges.contains(PC))
        Image.addSymbol(*Name, PC);
    }
  return llvm::Error::success();
}

// Stored tables are opt-in. Preserve the original container and never
// alias a transformed instruction mirror to the bytes from which it came.
llvm::Error mapData(const llvm::json::Object &Description, BinaryImage &Image) {
  const auto *Regions = Description.getArray("regions");
  if (!Regions)
    return llvm::Error::success();
  const auto CodeEnd = Image.Base + Image.Segments.front().Size;
  va_t Previous = 0;
  for (const auto &Item : *Regions) {
    auto *Row = Item.getAsObject();
    if (!Row)
      return invalid("invalid processor data region");
    auto VA = address(*Row, "address"), Offset = address(*Row, "offset"),
         Size = address(*Row, "size");
    auto Name = Row->getString("name");
    if (!VA || !Offset || !Size || !*Size || !Name || Name->empty() ||
        Name->contains('\0') || *Offset > Image.Raw.size() ||
        *Size > Image.Raw.size() - *Offset || *VA > UINT64_MAX - *Size ||
        *VA < Previous || (*VA < CodeEnd && *VA + *Size > Image.Base))
      return invalid("invalid or overlapping processor data region");
    Previous = *VA + *Size;
    auto &Segment = Image.Segments.emplace_back();
    auto &Section = Image.Sections.emplace_back();
    Section.Name = Section.SegmentName = Segment.Name = Name->str();
    Section.VA = Segment.VA = *VA;
    Section.Size = Section.FileSz = Segment.Size = Segment.FileSz = *Size;
    Section.FileOff = Segment.FileOff = *Offset;
    Section.Flags = Segment.Flags = SegmentFlags::Readable;
    Segment.Data.assign(Image.Raw.begin() + *Offset,
                        Image.Raw.begin() + *Offset + *Size);
    Section.Data = Segment.Data;
    Image.addSymbol(*Name, *VA, *Size);
  }
  return llvm::Error::success();
}

llvm::Expected<ProcessorMapping::Instruction>
decode(ProcessorImage &Image, llvm::ArrayRef<uint8_t> Bytes, va_t PC,
       bool Lift) {
  Bytes = Bytes.take_front(
      std::min(Bytes.size(), analysis::BytecodeInstructionByteLimit));
  ProcessorMapping::Instruction Row;
  std::string Error;
  if (!Image.Mapping->decode(llvm::toStringRef(Bytes), PC, Lift, Row, Error))
    return invalid(vaHex(PC) + ": " + Error);
  if (!Row.Size || Row.Size > Bytes.size() || Row.Text.empty())
    return invalid("invalid processor instruction at " + vaHex(PC));
  if (Lift && !Row.Unsupported.empty())
    return invalid(vaHex(PC) + ": " + Row.Text + ": " + Row.Unsupported);
  return Row;
}

// A processor may know the successor relation but not the register effects.
// Build display-only blocks, never surrogate operations or a source function.
llvm::Error prepareStructuralGraph(Session &S, ProcessorImage &Image,
                                   va_t Entry) {
  std::string Error;
  auto Request = Image.Mapping->request(Entry, "graph", Error);
  if (Request.empty())
    return invalid(Error);
  auto Graph = llvm::json::parse(Request);
  if (!Graph)
    return Graph.takeError();
  const auto *Rows = Graph->getAsArray();
  constexpr auto Limit = analysis::BytecodeDecodeLimits{}.MaxInstructions;
  if (!Rows || Rows->empty() || Rows->size() > Limit)
    return invalid("invalid processor graph size");

  const auto &Segment = S.Img.Segments.front();
  const llvm::ArrayRef<uint8_t> Code(Segment.Data);
  std::map<va_t, ProcessorImage::Instruction> Instructions;
  LowFunc F;
  F.AnalysisOnly = true;
  F.Entry = Entry;
  if (const auto *Symbol = S.Img.findSymbolAt(Entry))
    F.Name = Symbol->Name;
  std::map<va_t, int> IDs;
  for (const auto &Item : *Rows) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return invalid("invalid processor block");
    auto Start = address(*Row, "start"), End = address(*Row, "end");
    if (!Start || !End || *Start < Segment.VA || *Start >= *End ||
        *End > Segment.VA + Segment.Size || (IDs.empty() && *Start != Entry))
      return invalid("invalid processor block range");
    auto Next = IDs.lower_bound(*Start);
    if ((Next != IDs.end() && *End > Next->first) ||
        (Next != IDs.begin() &&
         F.Blocks[std::prev(Next)->second].EndAddr > *Start))
      return invalid("overlapping processor blocks");
    auto &B = F.Blocks.emplace_back();
    B.Id = F.Blocks.size() - 1;
    B.StartAddr = *Start;
    B.EndAddr = *End;
    IDs.emplace(*Start, B.Id);
    for (va_t PC = *Start; PC < *End;) {
      if (Instructions.size() >= Limit)
        return invalid("structural instruction budget exhausted");
      auto Inst =
          decode(Image, Code.slice(PC - Segment.VA, *End - PC), PC, false);
      if (!Inst)
        return Inst.takeError();
      Instructions.emplace(
          PC, ProcessorImage::Instruction{Inst->Size,
                                          std::move(Inst->Text),
                                          std::move(Inst->Unsupported),
                                          {},
                                          {}});
      PC += Inst->Size;
    }
  }
  for (auto &B : F.Blocks) {
    auto *Edges = (*Rows)[B.Id].getAsObject()->getArray("successors");
    if (!Edges || Edges->size() > 2)
      return invalid("invalid processor edge count");
    for (const auto &Edge : *Edges) {
      auto Target = Edge.getAsUINT64();
      if (!Target || !IDs.contains(*Target))
        return invalid("invalid processor successor");
      const int To = IDs.at(*Target);
      B.Succs.push_back(To);
      F.Blocks[To].Preds.push_back(B.Id);
    }
  }
  F.DecodedInstructionCount = Instructions.size();
  S.clearPipelineResult();
  S.PipeResult.LowFuncs.push_back(std::move(F));
  Image.Instructions = std::move(Instructions);
  return llvm::Error::success();
}

// Transfers are properties of the checked operations, never of their text.
void recordTransfers(ProcessorImage &Image, const LowFunc &F) {
  for (const auto &Block : F.Blocks) {
    for (const auto &Op : Block.Ops) {
      switch (Op.Opcode) {
      case NdOp::BRANCH:
      case NdOp::COND_BR:
      case NdOp::CALL: {
        auto &Row = Image.Instructions.at(Op.Addr);
        Row.Flow = Op.Opcode == NdOp::CALL     ? "call"
                   : Op.Opcode == NdOp::BRANCH ? "jump"
                                               : "cjump";
        Row.Target = Op.Inputs[0].Offset;
        break;
      }
      case NdOp::RETURN:
        Image.Instructions.at(Op.Addr).Flow = "ret";
        break;
      default:
        break;
      }
    }
  }
}

llvm::json::Object listingRow(va_t PC, const ProcessorImage::Instruction &Row,
                              llvm::ArrayRef<uint8_t> Bytes, unsigned Options) {
  auto [Mnemonic, Operands] = llvm::StringRef(Row.Text).split(' ');
  llvm::json::Object Item{{"addr", vaHex(PC)},
                          {"size", Row.Size},
                          {"bytes", llvm::toHex(Bytes, /*LowerCase=*/true)},
                          {"mnemonic", Mnemonic.str()},
                          {"op_str", Operands.str()}};
  if (!Row.Unsupported.empty()) {
    Item["unsupported"] = Row.Unsupported;
    Item["display_op_str"] = Operands.str() + " ; " + Row.Unsupported;
  }
  if ((Options & NEVERD_DISASM_FLOW) && !Row.Flow.empty()) {
    Item["flow"] = Row.Flow;
    if (Row.Target)
      Item["target"] = vaHex(*Row.Target);
  }
  return Item;
}

} // namespace

llvm::Expected<BinaryImage>
loadProcessorImage(Session &S, const std::filesystem::path &Path,
                   const LoaderChoice &Choice,
                   std::shared_ptr<ProcessorImage> &Processor) {
  auto *Runtime = S.PM.processor(Choice.ProcessorPlugin.c_str());
  if (!Runtime)
    return invalid(S.PM.lastError());
  auto Input = llvm::MemoryBuffer::getFile(pathToUTF8(Path), false, false);
  if (!Input)
    return llvm::errorCodeToError(Input.getError());
  auto Bytes = (*Input)->getBuffer();
  if (Bytes.empty() || Bytes.size() > BytecodeRecoveryInputLimit)
    return invalid("empty or oversized processor plugin input");
  llvm::json::Object Request{{"processor", Choice.Processor},
                             {"offset", Choice.Raw.Offset}};
  if (Choice.Raw.Entry)
    Request["entry"] = *Choice.Raw.Entry;
  auto Mapping =
      Runtime->openProcessor(Bytes, jsonToString(std::move(Request)));
  if (!Mapping)
    return invalid(Runtime->lastError().empty()
                       ? "plugin cannot open a processor image"
                       : Runtime->lastError());
  auto Description = llvm::json::parse(Mapping->Description);
  if (!Description)
    return Description.takeError();
  const auto *Root = Description->getAsObject();
  if (!Root)
    return invalid("missing processor image description");
  const auto Base = address(*Root, "base");
  const auto Entry = address(*Root, "entry");
  const auto Offset = address(*Root, "file_offset");
  const auto Size = Mapping->Code.size();
  if (!Base || !Entry || !Size || Size > BytecodeRecoveryInputLimit ||
      *Base > UINT64_MAX - Size ||
      (Offset && (*Offset > Bytes.size() || Size > Bytes.size() - *Offset)))
    return invalid("invalid processor image bounds");

  BinaryImage Image;
  // Raw owns the original container, not a transformed or rebased copy.
  // No native CPU, pointer width or calling convention is asserted.
  Image.Format = BinaryFormat::Raw;
  Image.Base = *Base;
  Image.Entry = *Entry;
  Image.Raw.assign(Bytes.begin(), Bytes.end());
  auto &Code = Image.Segments.emplace_back();
  Code.Name = Choice.Processor;
  Code.VA = Image.Base;
  Code.Size = Size;
  Code.FileOff = Offset.value_or(0);
  Code.FileSz = Offset ? Size : 0;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data.assign(Mapping->Code.begin(), Mapping->Code.end());
  auto &Section = Image.Sections.emplace_back();
  Section.Name = Section.SegmentName = Code.Name;
  Section.VA = Code.VA;
  Section.Size = Code.Size;
  Section.FileOff = Code.FileOff;
  Section.FileSz = Code.FileSz;
  Section.Flags = Code.Flags;
  Section.Data = Code.Data;

  auto Pending = std::make_shared<ProcessorImage>();
  Pending->Lift = Root->getBoolean("lift").value_or(false);
  Pending->GraphOnly = Root->getBoolean("graph_only").value_or(false);
  if (auto *Reports = Root->getObject("reports"))
    Pending->Reports = std::move(*Reports);
  Pending->BigEndian = Root->getString("byte_order") == "big";
  if (auto Error = mapFunctions(*Root, Image, *Pending))
    return Error;
  if (auto Error = mapData(*Root, Image))
    return Error;
  // Only the immutable callback context survives mapping.
  std::string().swap(Mapping->Code);
  std::string().swap(Mapping->Description);
  Pending->Mapping = std::move(Mapping);
  Processor = std::move(Pending);
  return Image;
}

bool prepareProcessorView(Session &S, va_t Entry, llvm::StringRef Stage) {
  S.clearError();
  auto &Image = *S.Processor;
  if (!S.PM.processor(S.LoadedChoice.ProcessorPlugin.c_str())) {
    S.setError(S.PM.lastError());
    return false;
  }
  if (Image.GraphOnly && Stage == "cfg" && Image.Ranges.contains(Entry)) {
    if (S.findLowFunc(Entry))
      return true;
    if (auto Error = prepareStructuralGraph(S, Image, Entry)) {
      S.setError(llvm::toString(std::move(Error)));
      return false;
    }
    return true;
  }
  if (!Image.Lift) {
    S.setError(S.LoadedChoice.Processor + " is disassembly-only");
    return false;
  }
  if (!Image.Ranges.contains(Entry)) {
    S.setError("no declared processor function at " + vaHex(Entry));
    return false;
  }
  const bool Check = Stage == "cfg" || Stage == "low";
  const bool LLVM = Stage == "llvmc";
  if (!Check && !LLVM && Stage != "source" && Stage != "c") {
    S.setError("processor image does not provide the " + Stage.str() + " view");
    return false;
  }
  const auto Route =
      LLVM ? Session::SourceRoute::LLVMC : Session::SourceRoute::ImageViewC;
  if (S.findLowFunc(Entry) && (Check || S.findFunctionSource(Entry, Route)))
    return true;
  std::string Error;
  auto Request = Image.Mapping->request(Entry,
                                        Check  ? "check"
                                        : LLVM ? "llvmc"
                                               : "pseudocode",
                                        Error);
  if (Request.empty()) {
    S.setError(Error);
    return false;
  }
  std::map<va_t, ProcessorImage::Instruction> Instructions;
  auto Decode = [&](llvm::ArrayRef<uint8_t> Bytes,
                    va_t PC) -> llvm::Expected<analysis::BytecodeEncoding> {
    auto Row = decode(Image, Bytes, PC, true);
    if (!Row)
      return Row.takeError();
    auto Encoding = analysis::readBytecodeEncoding(Row->Encoding);
    if (!Encoding)
      return Encoding.takeError();
    if (Encoding->Size != Row->Size)
      return invalid("processor encoding size disagrees with the listing");
    Instructions.emplace(PC, ProcessorImage::Instruction{
                                 Row->Size, std::move(Row->Text), {}, {}, {}});
    return Encoding;
  };
  CSourceMap Map;
  BytecodePresentation View;
  if (!Check && !LLVM)
    View.SourceMap = &Map;
  auto Result =
      recoverBytecode(S.Img.Segments.front().Data, Request, Decode, &View);
  if (!Result) {
    S.setError(S.LoadedChoice.Processor + ": " +
               llvm::toString(Result.takeError()));
    return false;
  }
  S.clearPipelineResult();
  S.PipeResult.LowFuncs = std::move(View.Functions);
  Image.Instructions = std::move(Instructions);
  recordTransfers(Image, S.PipeResult.LowFuncs.front());
  if (!Check)
    S.rememberFunctionSource(Entry, Route, std::move(Result->Source), &Map);
  return true;
}

llvm::Expected<llvm::json::Value>
processorDisassembly(Session &S, va_t Start, int Limit, unsigned Options,
                     std::optional<va_t> Entry) {
  auto &Image = *S.Processor;
  const auto &Segment = S.Img.Segments.front();
  const llvm::ArrayRef<uint8_t> Code(Segment.Data);
  llvm::json::Array Rows;
  if (Entry) {
    if (!prepareProcessorView(S, *Entry, "cfg"))
      return invalid(S.LastError);
    auto At = Image.Instructions.lower_bound(Start);
    for (; At != Image.Instructions.end() &&
           Rows.size() < static_cast<size_t>(Limit);
         ++At) {
      const auto &[PC, Row] = *At;
      Rows.push_back(
          listingRow(PC, Row, Code.slice(PC - Segment.VA, Row.Size), Options));
    }
    return llvm::json::Object{
        {"instructions", std::move(Rows)},
        {"next_address", At == Image.Instructions.end()
                             ? llvm::json::Value(nullptr)
                             : llvm::json::Value(vaHex(At->first))},
        {"lift_complete", Image.Lift}};
  }
  if (!S.PM.processor(S.LoadedChoice.ProcessorPlugin.c_str()))
    return invalid(S.PM.lastError());
  constexpr auto Budget = analysis::BytecodeDecodeLimits{}.MaxInstructions;
  for (va_t PC = std::max(Start, Segment.VA);
       PC < Segment.VA + Segment.Size &&
       (Limit <= 0 || Rows.size() < static_cast<size_t>(Limit));) {
    if (Rows.size() >= Budget)
      return invalid("linear processor instruction budget exhausted");
    const auto Window = Code.drop_front(PC - Segment.VA);
    auto Known = Image.Instructions.find(PC);
    if (Known != Image.Instructions.end()) {
      const auto &Row = Known->second;
      Rows.push_back(listingRow(PC, Row, Window.take_front(Row.Size), Options));
      PC += Row.Size;
      continue;
    }
    auto Row = decode(Image, Window, PC, false);
    if (!Row) {
      // A linear listing may keep the prefix, but it must not step over an
      // instruction of unknown width. Strict callers check the session error.
      S.setError(llvm::toString(Row.takeError()));
      break;
    }
    Rows.push_back(listingRow(
        PC,
        {Row->Size, std::move(Row->Text), std::move(Row->Unsupported), {}, {}},
        Window.take_front(Row->Size), Options));
    PC += Row->Size;
  }
  return Rows;
}

llvm::Expected<std::string> processorDisassemblyText(Session &S, va_t Start) {
  auto &Image = *S.Processor;
  if (!S.PM.processor(S.LoadedChoice.ProcessorPlugin.c_str()))
    return invalid(S.PM.lastError());
  const auto &Segment = S.Img.Segments.front();
  const llvm::ArrayRef<uint8_t> Code(Segment.Data);
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  auto Emit = [&](va_t PC, const auto &Row) {
    OS << vaHex(PC) << "  "
       << llvm::toHex(Code.slice(PC - Segment.VA, Row.Size), true) << "  "
       << Row.Text;
    if (!Row.Unsupported.empty())
      OS << " ; " << Row.Unsupported;
    OS << '\n';
  };
  auto Range = Image.Ranges.find(Start);
  if (Image.Lift && Range != Image.Ranges.end() &&
      prepareProcessorView(S, Start, "cfg")) {
    for (const auto &[PC, Row] : Image.Instructions)
      Emit(PC, Row);
  } else {
    // Unlike a graph, a listing can show instructions with a known length
    // and spelling but no semantics. Do not read into the next function.
    S.clearError();
    const va_t End =
        Range == Image.Ranges.end() ? Segment.VA + Segment.Size : Range->second;
    size_t Remaining = analysis::BytecodeDecodeLimits{}.MaxInstructions;
    for (va_t PC = Start; PC < End;) {
      if (!Remaining--)
        return invalid("linear processor instruction budget exhausted");
      auto Row =
          decode(Image, Code.slice(PC - Segment.VA, End - PC), PC, false);
      if (!Row)
        return Row.takeError();
      Emit(PC, *Row);
      PC += Row->Size;
    }
  }
  return Text;
}

} // namespace neverd::sdk
