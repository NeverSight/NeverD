//===- LinuxKernelModuleRequests.cpp - Guest module requests -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay ordered results from kernel/module/kmod.c. A recorded success
/// cannot make additional imports available or publish a new guest module.
#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
llvm::Expected<KernelModuleRequests>
KernelModuleRequests::decode(const llvm::json::Value &V, bool I386) {
  using namespace execution_json;
  const auto *Items = V.getAsArray();
  if (!Items || Items->empty() || Items->size() > 256)
    return failure("module_requests requires 1..256 ordered requests");
  KernelModuleRequests Out;
  // MODULE_NAME_LEN == MAX_PARAM_PREFIX_LEN == 64 - sizeof(unsigned long).
  const uint64_t MaxName = 64 - (I386 ? 4 : 8) - 1;
  for (const auto &Item : *Items) {
    const auto *O = Item.getAsObject();
    if (!O)
      return failure("module_requests requires objects");
    if (auto E = keys(*O, {"name", "wait", "result"}))
      return std::move(E);
    auto Name = text(*O, "name", MaxName);
    if (!Name)
      return Name.takeError();
    auto Wait = O->getBoolean("wait");
    auto Result = O->getInteger("result");
    if (!Wait || !Result || *Result < -4095 || *Result > (*Wait ? 65535 : 0))
      return failure("module_requests requires boolean wait and a zero, "
                     "negative errno or synchronous wait status");
    Out.Items.push_back({std::move(*Name), *Wait, int32_t(*Result)});
  }
  return Out;
}

llvm::Expected<uint64_t> KernelModuleRequests::consume(uint8_t Wait,
                                                       llvm::StringRef Name) {
  if (Next == Items.size())
    return failure("module_requests exhausted by __request_module");
  const auto &R = Items[Next];
  if (Wait != R.Wait || Name != R.Name)
    return failure("__request_module differs from the next module_requests "
                   "name or wait flag");
  ++Next;
  return uint64_t(int64_t(R.Result));
}

llvm::json::Object KernelModuleRequests::report() const {
  llvm::json::Array Done;
  for (const auto &R : llvm::ArrayRef(Items).take_front(Next))
    Done.push_back(llvm::json::Object{
        {"name", R.Name}, {"wait", R.Wait}, {"result", R.Result}});
  return llvm::json::Object{{"requests", "0x" + llvm::utohexstr(Items.size())},
                            {"consumed", "0x" + llvm::utohexstr(Next)},
                            {"records", std::move(Done)}};
}
} // namespace neverd::emulation::linux_supervisor
