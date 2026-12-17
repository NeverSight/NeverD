//===- GoInterfaceMethods.h - Go interface method names ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The methods each interface type of a Go module declares, as the runtime's
/// type metadata lists them: an itab's `fun` holds the code of an interface's
/// methods in the order its type lists them (runtime.itabInit), so a call
/// through `fun[k]` calls the k-th.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_GO_GOINTERFACEMETHODS_H
#define NEVERD_LOADER_GO_GOINTERFACEMETHODS_H

#include <map>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;

/// The methods of each interface type \p Img's Go module describes, by the
/// interface's name (`main.Shape`), in the order an itab's `fun` lists them.
/// Read from the interfaces the module's itabs are for and the types its
/// `typelinks` lists where it has one, for Go 1.18 and later on a 64-bit
/// target, whose names carry a varint length.  Empty where the image has no
/// such module or its metadata does not decode.
std::map<std::string, std::vector<std::string>>
goInterfaceMethods(const BinaryImage &Img);

} // namespace neverd

#endif // NEVERD_LOADER_GO_GOINTERFACEMETHODS_H
