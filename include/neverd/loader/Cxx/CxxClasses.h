//===- CxxClasses.h - C++ classes from run-time type information -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The classes a C++ image's run-time type information describes, their
/// bases and their virtual tables, read from the loaded image: no symbol is
/// needed, so a stripped image keeps them. The Itanium ABI's type
/// information is found by the class type information vtables it points to
/// and the Microsoft ABI's by its complete object locators.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CXX_CXXCLASSES_H
#define NEVERD_LOADER_CXX_CXXCLASSES_H

#include "neverd/Common.h"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;

/// The C++ ABI whose run-time type information describes a class.
enum class CxxRTTIABI : uint8_t { Itanium, Microsoft };

/// A base class, as the class's type information lists it.
struct CxxBaseClass {
  /// Demangled, or as the type information spells it where it does not
  /// demangle.
  std::string Name;
  /// Its type information; 0 where it is in another module, which a
  /// relocation names.
  va_t TypeInfo = 0;
  /// Where the base lies in the class. A virtual base lies where the
  /// virtual table says: Itanium gives where in the table that offset is,
  /// Microsoft where the virtual base table pointer lies (its pdisp).
  int64_t Offset = 0;
  bool Virtual = false;
  bool Public = true;
};

/// One function slot of a virtual table.
struct CxxVirtualSlot {
  /// The function, or 0 for one in another module.
  va_t Function = 0;
  /// The symbol a relocation binds the slot to, where it binds one, as a
  /// pure virtual slot binds __cxa_pure_virtual.
  std::string Symbol;
};

/// A virtual table of a class: what a virtual table pointer in the class,
/// or in one of its bases, holds.
struct CxxVirtualTable {
  /// The address a virtual table pointer holds: the first function slot.
  va_t Address = 0;
  /// How far the subobject that points to it lies into the complete object.
  int64_t Offset = 0;
  std::vector<CxxVirtualSlot> Slots;
};

struct CxxClass {
  /// Demangled, as `ns::Box<int>`.
  std::string Name;
  /// As the type information spells it: `N2ns3BoxIiEE`, `.?AV?$Box@H@ns@@`.
  std::string MangledName;
  CxxRTTIABI ABI = CxxRTTIABI::Itanium;
  /// The type information: an Itanium typeinfo object, a Microsoft type
  /// descriptor.
  va_t TypeInfo = 0;
  /// Direct bases (Itanium) or every base, direct or not (Microsoft, whose
  /// hierarchy descriptor lists them all), in the type information's order.
  std::vector<CxxBaseClass> Bases;
  /// By address.
  std::vector<CxxVirtualTable> VirtualTables;
};

/// The classes the image's run-time type information describes, by type
/// information address. Itanium also lists a class without virtual
/// functions whose typeinfo the image holds (one a throw or typeid needs),
/// with no virtual table; Microsoft finds classes by their tables' locators,
/// so only those with virtual functions. A class whose type information only
/// another module holds is not listed, though it may be a base. Nothing states
/// where a virtual table ends: its slots end at the first word that is no
/// function, and before any address that starts another object, which the
/// image's data symbols and \p ObjectStarts (as the data addresses its code
/// refers to) give.
std::vector<CxxClass>
recoverCxxClasses(const BinaryImage &Image,
                  const std::set<va_t> *ObjectStarts = nullptr);

} // namespace neverd

#endif // NEVERD_LOADER_CXX_CXXCLASSES_H
