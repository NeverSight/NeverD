//===- MobileDalvik.h - Mobile source recovery declarations ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Mobile source recovery declarations.
//===----------------------------------------------------------------------===//
#pragma once

#include "MobileCommon.h"

#include "neverd/dalvik/Model.h"

namespace neverd::mobile::dalvik {
llvm::json::Object recoverJava(const ClassMap &classes, Budget &budget);
} // namespace neverd::mobile::dalvik
