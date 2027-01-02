//===- SourceFrameObject.h - Read-only stack object evidence ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Facts shared by the MedIR proof, the C source pages and the two readers.
/// This header deliberately has no IR, JSON or platform header dependencies.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_SOURCEFRAMEOBJECT_H
#define NEVERD_IR_MED_SOURCEFRAMEOBJECT_H

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace neverd {

/// One proven start in a single settled record, in ascending byte order.
/// A wide view is an interior address of the preceding wide storage, not
/// permission to shorten the latter at this offset. A GuardedSize has an
/// earlier, independently borrowed high half; only the late use sees both.
struct SourceFrameObject {
  enum class Kind {
    Handle,
    UnicodeString,
    WideBuffer,
    WideView,
    PointerOutput,
    ByteOutput,
    LinuxX64Stat,
    Word,
    GuardedSize,
    ULong,
    LargeInteger,
    ObjectAttributes,
    Pointer,
    Unobserved
  };
  Kind Type;
  int64_t Offset;
  /// When the partition ends at an independently proved saved stack guard,
  /// its signed entry-SP offset. Not part of the record's byte count.
  std::optional<int64_t> FollowingGuard = std::nullopt;
};

constexpr std::string_view frameObjectKind(SourceFrameObject::Kind K) {
  using Kind = SourceFrameObject::Kind;
  switch (K) {
  case Kind::Handle:
    return "handle";
  case Kind::UnicodeString:
    return "unicode";
  case Kind::WideBuffer:
    return "wide";
  case Kind::WideView:
    return "wide_view";
  case Kind::PointerOutput:
    return "pointer_output";
  case Kind::ByteOutput:
    return "byte_output";
  case Kind::LinuxX64Stat:
    return "linux_x64_stat";
  case Kind::Word:
    return "word";
  case Kind::GuardedSize:
    return "guarded_size";
  case Kind::ULong:
    return "ulong";
  case Kind::LargeInteger:
    return "large_integer";
  case Kind::ObjectAttributes:
    return "object_attributes";
  case Kind::Pointer:
    return "pointer";
  case Kind::Unobserved:
    return "unobserved";
  }
  return {};
}

namespace win64 {

/// Fixed, synchronous borrows, not a list of call sequences. Positions are
/// zero-based. No unlisted parameter may carry a pointer into this frame.
/// A full-size argument is eligible only after the independent lifetime proof.
struct FrameArgument {
  unsigned Position = ~0u;
  SourceFrameObject::Kind Type{};
};

struct FrameConsumer {
  std::string_view Name;
  unsigned Arity;
  std::array<FrameArgument, 3> Arguments;
  std::string_view Module = "ntoskrnl.exe";
  unsigned LargeValue = ~0u; // By value, not a pointer into the caller.

  constexpr const FrameArgument *argument(unsigned I) const {
    for (const auto &A : Arguments)
      if (A.Position == I)
        return &A;
    return nullptr;
  }
};

inline constexpr auto kFrameConsumers = [] {
  using Kind = SourceFrameObject::Kind;
  return std::array{
      FrameConsumer{"HalTranslateBusAddress",
                    5,
                    {{{3, Kind::ULong}, {4, Kind::LargeInteger}}},
                    "hal.dll",
                    2},
      FrameConsumer{"ZwMapViewOfSection",
                    10,
                    {{{2, Kind::Pointer},
                      {5, Kind::LargeInteger},
                      {6, Kind::GuardedSize}}}},
      FrameConsumer{"ObReferenceObjectByHandle", 6, {{{4, Kind::Pointer}}}},
      FrameConsumer{"ZwOpenSection",
                    3,
                    {{{0, Kind::Pointer}, {2, Kind::ObjectAttributes}}}},
      FrameConsumer{"RtlInitUnicodeString", 2, {{{0, Kind::UnicodeString}}}}};
}();

constexpr const FrameConsumer *frameConsumer(std::string_view Name) {
  for (const auto &C : kFrameConsumers)
    if (C.Name == Name)
      return &C;
  return nullptr;
}

constexpr bool hasWholeBorrow(std::string_view Name) {
  if (const auto *C = frameConsumer(Name))
    for (const auto &A : C->Arguments)
      if (A.Type == SourceFrameObject::Kind::GuardedSize)
        return true;
  return false;
}

/// The natural Win64 OBJECT_ATTRIBUTES layout. The descriptor link is an
/// internal alias, not a pointer-sized scalar that can be freely copied.
struct AttributeField {
  std::string_view Name;
  unsigned Offset;
  enum { DWord, Pointer, Descriptor } Type;
  constexpr unsigned bytes() const { return Type == DWord ? 4 : 8; }
};
inline constexpr unsigned kAttributeBytes = 48;
inline constexpr std::array kAttributeFields{
    AttributeField{"Length", 0, AttributeField::DWord},
    AttributeField{"RootDirectory", 8, AttributeField::Pointer},
    AttributeField{"ObjectName", 16, AttributeField::Descriptor},
    AttributeField{"Attributes", 24, AttributeField::DWord},
    AttributeField{"SecurityDescriptor", 32, AttributeField::Pointer},
    AttributeField{"SecurityQualityOfService", 40, AttributeField::Pointer}};

constexpr unsigned borrowBytes(SourceFrameObject::Kind Type) {
  using Kind = SourceFrameObject::Kind;
  switch (Type) {
  case Kind::ULong:
    return 4;
  case Kind::Word:
  case Kind::GuardedSize:
  case Kind::LargeInteger:
  case Kind::Pointer:
    return 8;
  case Kind::UnicodeString:
    return 16;
  case Kind::ObjectAttributes:
    return kAttributeBytes;
  default:
    return 0;
  }
}

constexpr std::string_view recordName(SourceFrameObject::Kind Type) {
  using Kind = SourceFrameObject::Kind;
  switch (Type) {
  case Kind::LargeInteger:
    return "_LARGE_INTEGER";
  case Kind::UnicodeString:
    return "_UNICODE_STRING";
  case Kind::ObjectAttributes:
    return "_OBJECT_ATTRIBUTES";
  default:
    return {};
  }
}

} // namespace win64
} // namespace neverd

#endif // NEVERD_IR_MED_SOURCEFRAMEOBJECT_H
