//===- ProcedureSignature.cpp - What procedures take and return -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/ProcedureSignature.h"

using namespace neverd;

CallSignature
neverd::microsoftCallSignature(const ProcedureSignature &Signature) {
  CallSignature Call;
  Call.Result = Signature.Result;
  if (Signature.InstanceMethod)
    Call.Parameters.push_back(NdType::makePtr());
  if (Signature.ResultByAddress) {
    Call.ResultAddress = Call.Parameters.size();
    Call.Parameters.push_back(NdType::makePtr(Signature.Result));
    Call.Result = Call.Parameters.back();
  }
  Call.Parameters.insert(Call.Parameters.end(), Signature.Parameters.begin(),
                         Signature.Parameters.end());
  if (Signature.ConstructsVirtualBases)
    Call.Parameters.push_back(NdType::makeInt(sizeof(int32_t)));
  if (Signature.Constructor)
    Call.Result = NdType::makePtr();
  return Call;
}
