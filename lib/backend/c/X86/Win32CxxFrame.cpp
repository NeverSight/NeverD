//===- Win32CxxFrame.cpp - Fixed PE32 C++ frames and callees -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check both ends of the native frame, including the words examined by
/// the runtime, and the complete code of small non-throwing object helpers.
//===----------------------------------------------------------------------===//

#include "Win32CxxFrame.h"

#include "neverd/loader/COFF/COFFRegistrationEH.h"

#include "llvm/Support/Endian.h"

namespace neverd::c_stub::win32_cxx {

const uint8_t *Code::read(unsigned Size) const {
  if (PC < Image.Base || PC > UINT32_MAX ||
      Size > uint64_t(UINT32_MAX) + 1 - PC ||
      !Image.hasExecutableCodeOwnerRange(PC, Size))
    return nullptr;
  const auto *S = Image.getSegmentFor(PC);
  if (!S || S->isWritable() || !S->isReadable())
    return nullptr;
  return Image.readVA(PC, Size);
}

bool Code::take(llvm::ArrayRef<uint8_t> Bytes) {
  const auto *P = read(Bytes.size());
  if (!P || llvm::ArrayRef(P, Bytes.size()) != Bytes)
    return false;
  PC += Bytes.size();
  return true;
}

uint32_t Code::word() {
  const auto *P = read(4);
  if (!P) {
    PC = InvalidVA;
    return 0;
  }
  PC += 4;
  return llvm::support::endian::read32le(P);
}

va_t Code::target() {
  const auto Disp = word();
  return PC == InvalidVA ? 0 : uint32_t(PC) + Disp;
}

std::optional<Frame> Frame::read(const BinaryImage &Image,
                                 const ExceptionFunction &Function,
                                 unsigned Arguments) {
  const auto &R = *Function.Registration;
  const auto Bias = R.cxxRuntimeFrameOffset();
  if (!Bias || R.RealignedFrame)
    return std::nullopt;
  const auto ABI = coff_loader::getCheckedX86CxxHandlerABI(Image, Function);
  if (!ABI)
    return std::nullopt;
  Frame F;
  F.Bias = *Bias;
  Code C{Image, Function.CodeRange.Begin};
  if (F.Bias) {
    // LLVM puts the three saved nonvolatiles above the registration record.
    if (!ABI->CookieGuards.empty() ||
        !C.take({0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xec}))
      return std::nullopt;
    const auto *Size = C.read(1);
    if (!Size || *Size > INT8_MAX)
      return std::nullopt;
    F.Bottom = -12 - *Size;
    F.Top = -28;
    ++C.PC;
    // Clang can load the incoming argument before copying ESP via EAX.
    // Both the parent and each catch then have room for two call words.
    if (Arguments)
      C.take({0x8b, 0x45, 8});
    if (C.take({0x89, 0xe0, 0x89, 0x45, 0xe4})) {
      F.Outgoing = 8;
      if (F.Bottom + F.Outgoing > F.Top)
        return std::nullopt;
    } else if (!C.take({0x89, 0x65, 0xe4}))
      return std::nullopt;
    if (!C.take({0xc7, 0x45, 0xf0, 0xff, 0xff, 0xff, 0xff, 0x8d, 0x45, 0xe8,
                 0xc7, 0x45, 0xec}) ||
        C.word() != R.HandlerVA ||
        !C.take({0x64, 0x8b, 0x0d, 0, 0, 0, 0, 0x89, 0x4d, 0xe8}) ||
        C.PC != R.ChainInstallVA || !C.take({0x64, 0xa3, 0, 0, 0, 0}))
      return std::nullopt;
  } else {
    if (!C.take({0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68}) ||
        C.word() != R.HandlerVA || !C.take({0x64, 0xa1, 0, 0, 0, 0, 0x50}))
      return std::nullopt;
    const bool Early =
        C.PC == R.ChainInstallVA && C.take({0x64, 0x89, 0x25, 0, 0, 0, 0});
    F.Bottom = C.take({0x51}) ? -16 : -12;
    if (!C.take({0x83, 0xec}))
      return std::nullopt;
    const auto *Size = C.read(1);
    if (!Size || *Size > INT8_MAX)
      return std::nullopt;
    F.Bottom -= *Size;
    ++C.PC;
    F.Top = -16;
    F.Cookie = ABI->SecurityCookieVA;
    if (C.take({0xa1})) {
      if (!F.Cookie || C.word() != F.Cookie ||
          !C.take({0x33, 0xc5, 0x89, 0x45, 0xec}))
        return std::nullopt;
      F.CheckOnReturn = true;
      F.Top -= 4;
    }
    if (!C.take({0x53, 0x56, 0x57}))
      return std::nullopt;
    if (!Early) {
      if (!F.Cookie ||
          (!F.CheckOnReturn && (!C.take({0xa1}) || C.word() != F.Cookie ||
                                !C.take({0x33, 0xc5}))) ||
          !C.take({0x50, 0x8d, 0x45, 0xf4}) || C.PC != R.ChainInstallVA ||
          !C.take({0x64, 0xa3, 0, 0, 0, 0}))
        return std::nullopt;
    }
    if (!C.take({0x89, 0x65, 0xf0}) || Early != !F.Cookie ||
        ABI->CookieGuards.size() !=
            unsigned(!Early) + unsigned(F.CheckOnReturn))
      return std::nullopt;
    // Handler displacements start at the registration node, EBP-12.
    // Protected cells are outside the interval admitted by local().
    for (unsigned I = 0; I < ABI->CookieGuards.size(); ++I) {
      const auto &G = ABI->CookieGuards[I];
      if (G.XOROffset != 12 || G.CookieOffset != (I ? -8 : F.Bottom - 4))
        return std::nullopt;
    }
  }
  if (F.Bottom >= F.Top || (F.Bottom % 4) != 0)
    return std::nullopt;
  F.Body = C.PC;
  return F;
}

bool Frame::finish(Code C) const {
  // The caller has proved the load of the previous link and its FS store.
  if (Bias)
    return C.take(
        {0x83, 0xc4, uint8_t(-Bottom - 12), 0x5e, 0x5f, 0x5b, 0x5d, 0xc3});
  if ((Cookie && !C.take({0x59})) || !C.take({0x5f, 0x5e, 0x5b}))
    return false;
  if (CheckOnReturn) {
    if (!C.take({0x8b, 0x4d, 0xec, 0x33, 0xcd, 0xe8}))
      return false;
    const auto Check =
        coff_loader::getCheckedX86CookieCheckSuccessPath(C.Image, C.target());
    if (!Check || Check->SecurityCookieVA != Cookie)
      return false;
  }
  return C.take({0x8b, 0xe5, 0x5d, 0xc3});
}

bool Frame::enterCatch(Code &C) const {
  return !Bias ||
         C.take({0x55, 0x83, 0xec, 8, 0x83, 0xc5, 12, 0x89, 0x65, 0xe4});
}

bool Frame::resume(Code &C) const { return !Bias || C.take({0x83, 0xc5, 12}); }

// A vptr is never read by this projection. Require both stores to refer to
// immutable image tables and reject any other effect of the base constructor.
static bool table(Code &C) {
  const auto VA = C.word();
  const auto *S = C.Image.getSegmentFor(VA);
  return S && S->isReadable() && !S->isWritable() && !S->isExecutable() &&
         C.Image.readVA(VA, 4);
}

std::optional<Constructor> constructor(Code C) {
  using K = Constructor;
  // A clang-cl thiscall can spill ECX, use the outgoing word of its
  // own frame to call the base, and restore ESP after the callee pop.
  if (C.take({0x55, 0x89, 0xe5})) {
    if (C.take({0x50, 0x8b, 0x45, 8, 0x89, 0x4d, 0xfc, 0x8b, 0x45, 0xfc, 0x8b,
                0x4d, 8,    0x89, 8, 0x83, 0xc4, 4,    0x5d, 0xc2, 4,    0}))
      return K{K::Word, K::Stack};
    if (!C.take({0x83, 0xec, 12,   0x8b, 0x45, 8,    0x89, 0x4d,
                 0xfc, 0x8b, 0x4d, 0xfc, 0x89, 0x4d, 0xf8, 0x8b,
                 0x45, 8,    0x89, 4,    0x24, 0xe8}))
      return std::nullopt;
    Code Base{C.Image, C.target()};
    if (C.take({0x83, 0xec, 4, 0x8b, 0x45, 0xf8, 0x8d, 0x0d}) && table(C) &&
        C.take({0x89, 8, 0x83, 0xc4, 12, 0x5d, 0xc2, 4, 0}) &&
        Base.take({0x55, 0x89, 0xe5, 0x50, 0x8b, 0x45, 8, 0x89, 0x4d, 0xfc,
                   0x8b, 0x45, 0xfc, 0x8d, 0x0d}) &&
        table(Base) &&
        Base.take({0x89, 8, 0x8b, 0x4d, 8, 0x89, 0x48, 4, 0x83, 0xc4, 4, 0x5d,
                   0xc2, 4, 0}))
      return K{K::WithBase, K::Stack};
    return std::nullopt;
  }
  if (C.take({0x89, 0xc8, 0x89, 0x11, 0xc3}))
    return K{K::Word, K::EDX, 0, true};
  if (C.take({0x8b, 0x44, 0x24, 4, 0x89, 0x01, 0x8b, 0xc1, 0xc2, 4, 0}))
    return K{K::Word, K::Stack, 0, true};
  if (C.take({0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc})) {
    if (C.take({0x8b, 0x45, 0xfc, 0x8b, 0x4d, 8, 0x89, 8, 0x8b, 0x45, 0xfc,
                0x8b, 0xe5, 0x5d, 0xc2, 4, 0}))
      return K{K::Word, K::Stack};
    if (C.take({0x8b, 0x45, 8, 0x50, 0x8b, 0x4d, 0xfc, 0xe8})) {
      Code Base{C.Image, C.target()};
      if (C.take({0x8b, 0x4d, 0xfc, 0xc7, 1}) && table(C) &&
          C.take({0x8b, 0x45, 0xfc, 0x8b, 0xe5, 0x5d, 0xc2, 4, 0}) &&
          Base.take({0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc, 0x8b, 0x45, 0xfc,
                     0xc7, 0}) &&
          table(Base) &&
          Base.take({0x8b, 0x4d, 0xfc, 0x8b, 0x55, 8, 0x89, 0x51, 4, 0x8b, 0x45,
                     0xfc, 0x8b, 0xe5, 0x5d, 0xc2, 4, 0}))
        return K{K::WithBase, K::Stack, 0, true};
    }
  } else if (C.take({0xff, 0x74, 0x24, 4, 0xe8})) {
    Code Base{C.Image, C.target()};
    if (C.take({0xc7, 1}) && table(C) && C.take({0x8b, 0xc1, 0xc2, 4, 0}) &&
        Base.take({0x8b, 0x44, 0x24, 4, 0x89, 0x41, 4, 0x8b, 0xc1, 0xc7, 1}) &&
        table(Base) && Base.take({0xc2, 4, 0}))
      return K{K::WithBase, K::Stack, 0, true};
  } else if (C.take({0x56, 0x89, 0xce, 0xe8})) {
    Code Base{C.Image, C.target()};
    if (C.take({0xc7, 6}) && table(C) && C.take({0x89, 0xf0, 0x5e, 0xc3}) &&
        Base.take({0x89, 0xc8, 0xc7, 1}) && table(Base) &&
        Base.take({0xc7, 0x41, 4})) {
      const auto Value = Base.word();
      if (Base.take({0xc3}))
        return K{K::WithBase, K::Immediate, Value, true};
    }
  }
  return std::nullopt;
}

bool emptyDestructor(Code C) {
  if (C.take({0xc3}) || C.take({0xc2, 0, 0}))
    return true;
  if (C.take(
          {0x55, 0x89, 0xe5, 0x50, 0x89, 0x4d, 0xfc, 0x8b, 0x4d, 0xfc, 0xe8})) {
    Code Base{C.Image, C.target()};
    return C.take({0x83, 0xc4, 4, 0x5d, 0xc3}) &&
           Base.take({0x55, 0x89, 0xe5, 0x50, 0x89, 0x4d, 0xfc, 0x83, 0xc4, 4,
                      0x5d, 0xc3});
  }
  if (!C.take(
          {0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc, 0x8b, 0x4d, 0xfc, 0xe8}))
    return false;
  Code Base{C.Image, C.target()};
  C.take({0x90}); // MSVC may pad the return address after the base call.
  return C.take({0x8b, 0xe5, 0x5d, 0xc3}) &&
         Base.take({0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc, 0x8b, 0xe5, 0x5d,
                    0xc3});
}

va_t incrementWord(Code C) {
  if (C.take({0x55, 0x89, 0xe5, 0x50, 0x89, 0x4d, 0xfc, 0x8b, 0x45, 0xfc, 0x8b,
              8, 0xa1})) {
    const auto Word = C.word();
    return C.take({1, 0xc8, 0xa3}) && C.word() == Word &&
                   C.take({0x83, 0xc4, 4, 0x5d, 0xc3})
               ? Word
               : 0;
  }
  if (C.take({0x8b, 1, 1, 5})) {
    const auto Word = C.word();
    return C.take({0xc3}) ? Word : 0;
  }
  if (C.take({0x8b, 1, 0x8b, 0x0d})) {
    const auto Word = C.word();
    return C.take({3, 0xc8, 0x89, 0x0d}) && C.word() == Word && C.take({0xc3})
               ? Word
               : 0;
  }
  const bool Local = C.take({0x55, 0x8b, 0xec, 0x51, 0x89, 0x4d, 0xfc});
  if (!C.take({0xa1}))
    return 0;
  const auto Word = C.word();
  return (!Local || C.take({0x8b, 0x4d, 0xfc})) && C.take({3, 1, 0xa3}) &&
                 C.word() == Word && (!Local || C.take({0x8b, 0xe5, 0x5d})) &&
                 C.take({0xc3})
             ? Word
             : 0;
}

std::optional<Cleanup> cleanup(Code C, const Frame &Layout) {
  if ((Layout.Bias && !C.take({0x55, 0x83, 0xec, 8, 0x83, 0xc5, 12})) ||
      !C.take({0x8d, 0x4d}))
    return std::nullopt;
  const auto *Slot = C.read(1);
  if (!Slot || !Layout.local(int8_t(*Slot), 4))
    return std::nullopt;
  ++C.PC;
  if (!C.take({uint8_t(Layout.Bias ? 0xe8 : 0xe9)}))
    return std::nullopt;
  const auto Word = incrementWord({C.Image, C.target()});
  if (!Word || (Layout.Bias && !C.take({0x83, 0xc4, 8, 0x5d, 0xc3})))
    return std::nullopt;
  return Cleanup{int8_t(*Slot), Word};
}

} // namespace neverd::c_stub::win32_cxx
