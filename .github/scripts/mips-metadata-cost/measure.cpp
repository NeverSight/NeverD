#include "llvm/ADT/StringRef.h"
#include "llvm/LTO/LTO.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <ctime>
#include <vector>
using namespace llvm;
#include "llvm/IR/LLVMContext.h"

#include <string>
static int verifyRegistry() {
  LLVMContext a, b;
  SmallVector<StringRef> names;
  a.getMDKindNames(names);
  unsigned fixed = 0;
#define LLVM_FIXED_MD_KIND(Id, Name, Value)                                    \
  if (fixed != Value || names[fixed] != Name ||                                \
      a.getMDKindID(Name) != LLVMContext::Id)                                  \
    return 4;                                                                  \
  ++fixed;
#include "llvm/IR/FixedMetadataKinds.def"
#undef LLVM_FIXED_MD_KIND
  if (fixed != names.size())
    return 5;
  std::vector<std::string> keys;
  for (unsigned i = 0; i < 256; ++i)
    keys.push_back("local.kind." + std::to_string(i));
  for (unsigned i = 0; i < keys.size(); ++i)
    if (a.getMDKindID(keys[i]) != fixed + i ||
        b.getMDKindID(keys[keys.size() - i - 1]) != fixed + i)
      return 6;
  for (LLVMContext *ctx : {&a, &b}) {
    ctx->getMDKindNames(names);
    if (names.size() != fixed + keys.size())
      return 7;
    for (unsigned i = 0; i < names.size(); ++i)
      if (ctx->getMDKindID(names[i]) != i)
        return 8;
    for (unsigned i = 0; i < keys.size(); ++i)
      if (names[fixed + i] != keys[ctx == &a ? i : keys.size() - i - 1])
        return 9;
  }
  outs() << fixed << " fixed and " << keys.size()
         << " custom IDs in two independent orders\n";
  return 0;
}

#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
static int roundtrip() {
  LLVMContext from, to;
  std::vector<std::string> keys;
  for (unsigned n : {1, 7, 8, 9, 15, 16, 28, 29, 31, 32, 33, 63, 64, 127, 512})
    keys.push_back(std::string(n, 'x'));
  for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    to.getMDKindID(*it);
  if (from.getMDKindID(keys.front()) == to.getMDKindID(keys.front()))
    return 11;
  Module m("metadata-storage", from);
  auto ty = FunctionType::get(Type::getVoidTy(from), false);
  auto f = Function::Create(ty, GlobalValue::ExternalLinkage, "ordinary", m);
  auto ret = ReturnInst::Create(from, BasicBlock::Create(from, "entry", f));
  for (const auto &key : keys)
    ret->setMetadata(key, MDNode::get(from, {MDString::get(from, key)}));
  SmallVector<char, 0> buf;
  raw_svector_ostream os(buf);
  WriteBitcodeToFile(m, os);
  ExitOnError check;
  auto parsed = check(parseBitcodeFile(
      MemoryBufferRef(StringRef(buf.data(), buf.size()), "replay.bc"), to));
  const auto &inst = parsed->getFunction("ordinary")->back().back();
  for (const auto &key : keys) {
    const auto *md = inst.getMetadata(key);
    if (!md || md->getNumOperands() != 1)
      return 12;
    const auto *v = dyn_cast_or_null<MDString>(md->getOperand(0));
    if (!v || v->getString() != key)
      return 13;
  }
  parsed->print(outs(), nullptr);
  return 0;
}
int main(int argc, char **argv) {
  if (argc == 2 && StringRef(argv[1]) == "roundtrip")
    return roundtrip();
  if (argc == 2 && StringRef(argv[1]) == "verify")
    return verifyRegistry();
  if (argc < 3)
    return 1;
  unsigned iterations = unsigned(std::strtoul(argv[1], nullptr, 10));
  bool dump = StringRef(argv[1]) == "symbols";
  if (dump)
    iterations = 1;
  if (!iterations || iterations > 100000)
    return 2;
  ExitOnError Check;
  std::vector<std::unique_ptr<MemoryBuffer>> Inputs;
  for (int i = 2; i != argc; ++i) {
    auto Buf = MemoryBuffer::getFile(argv[i]);
    if (!Buf)
      return 3;
    Inputs.push_back(std::move(*Buf));
  }
  const auto now = [] {
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts))
      std::abort();
    return uint64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
  };
  uint64_t count = 0, check = 0, begin = now();
  for (unsigned i = 0; i != iterations; ++i)
    for (auto &buf : Inputs) {
      auto f = Check(lto::InputFile::create(buf->getMemBufferRef()));
      for (auto &sym : f->symbols()) {
        if (dump)
          outs() << sym.getName() << ' ' << sym.isUndefined() << ' '
                 << sym.isCommon() << ' ' << sym.isWeak() << ' '
                 << sym.getVisibility() << '\n';
        ++count;
        check += sym.getName().size() + sym.isUndefined() + sym.isCommon();
      }
    }
  uint64_t duration = now() - begin;
  if (dump)
    return 0;
  outs() << count << ' ' << check << ' ' << duration << '\n';
}
