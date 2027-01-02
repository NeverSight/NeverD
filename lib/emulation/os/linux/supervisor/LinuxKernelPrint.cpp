//===- LinuxKernelPrint.cpp - Guest integer formatting and log records
//-----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode a closed subset of the kernel format grammar. Never pass a guest
/// format to host printf. Keep log records in this execution's report.

#include "LinuxKernelPrint.h"

#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"

#include <charconv>
#include <iterator>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace limits::emulation;

llvm::Expected<int> field(llvm::StringRef &Text, NextWord Next) {
  if (Text.consume_front("*")) {
    auto Value = Next();
    if (!Value)
      return Value.takeError();
    const auto N = int32_t(*Value);
    if (N < -int(kLinuxKernelMaxFormatBytes) ||
        N > int(kLinuxKernelMaxFormatBytes))
      return failure("kernel format width or precision exceeds limit");
    return N;
  }
  int N = 0;
  while (!Text.empty() && llvm::isDigit(Text.front())) {
    N = N * 10 + (Text.front() - '0');
    if (N > int(kLinuxKernelMaxFormatBytes))
      return failure("kernel format width or precision exceeds limit");
    Text = Text.drop_front();
  }
  return N;
}

// Linux v6.12 lib/errname.c with SYMBOLIC_ERRNAME on x86 and arm64.
// Guest numbers and aliases are independent of the host C library.
const char *errorPointerName(unsigned Error) {
  static constexpr const char *Generic[] = {nullptr,
                                            "-EPERM",
                                            "-ENOENT",
                                            "-ESRCH",
                                            "-EINTR",
                                            "-EIO",
                                            "-ENXIO",
                                            "-E2BIG",
                                            "-ENOEXEC",
                                            "-EBADF",
                                            "-ECHILD",
                                            "-EAGAIN",
                                            "-ENOMEM",
                                            "-EACCES",
                                            "-EFAULT",
                                            "-ENOTBLK",
                                            "-EBUSY",
                                            "-EEXIST",
                                            "-EXDEV",
                                            "-ENODEV",
                                            "-ENOTDIR",
                                            "-EISDIR",
                                            "-EINVAL",
                                            "-ENFILE",
                                            "-EMFILE",
                                            "-ENOTTY",
                                            "-ETXTBSY",
                                            "-EFBIG",
                                            "-ENOSPC",
                                            "-ESPIPE",
                                            "-EROFS",
                                            "-EMLINK",
                                            "-EPIPE",
                                            "-EDOM",
                                            "-ERANGE",
                                            "-EDEADLK",
                                            "-ENAMETOOLONG",
                                            "-ENOLCK",
                                            "-ENOSYS",
                                            "-ENOTEMPTY",
                                            "-ELOOP",
                                            nullptr,
                                            "-ENOMSG",
                                            "-EIDRM",
                                            "-ECHRNG",
                                            "-EL2NSYNC",
                                            "-EL3HLT",
                                            "-EL3RST",
                                            "-ELNRNG",
                                            "-EUNATCH",
                                            "-ENOCSI",
                                            "-EL2HLT",
                                            "-EBADE",
                                            "-EBADR",
                                            "-EXFULL",
                                            "-ENOANO",
                                            "-EBADRQC",
                                            "-EBADSLT",
                                            nullptr,
                                            "-EBFONT",
                                            "-ENOSTR",
                                            "-ENODATA",
                                            "-ETIME",
                                            "-ENOSR",
                                            "-ENONET",
                                            "-ENOPKG",
                                            "-EREMOTE",
                                            "-ENOLINK",
                                            "-EADV",
                                            "-ESRMNT",
                                            "-ECOMM",
                                            "-EPROTO",
                                            "-EMULTIHOP",
                                            "-EDOTDOT",
                                            "-EBADMSG",
                                            "-EOVERFLOW",
                                            "-ENOTUNIQ",
                                            "-EBADFD",
                                            "-EREMCHG",
                                            "-ELIBACC",
                                            "-ELIBBAD",
                                            "-ELIBSCN",
                                            "-ELIBMAX",
                                            "-ELIBEXEC",
                                            "-EILSEQ",
                                            "-ERESTART",
                                            "-ESTRPIPE",
                                            "-EUSERS",
                                            "-ENOTSOCK",
                                            "-EDESTADDRREQ",
                                            "-EMSGSIZE",
                                            "-EPROTOTYPE",
                                            "-ENOPROTOOPT",
                                            "-EPROTONOSUPPORT",
                                            "-ESOCKTNOSUPPORT",
                                            "-EOPNOTSUPP",
                                            "-EPFNOSUPPORT",
                                            "-EAFNOSUPPORT",
                                            "-EADDRINUSE",
                                            "-EADDRNOTAVAIL",
                                            "-ENETDOWN",
                                            "-ENETUNREACH",
                                            "-ENETRESET",
                                            "-ECONNABORTED",
                                            "-ECONNRESET",
                                            "-ENOBUFS",
                                            "-EISCONN",
                                            "-ENOTCONN",
                                            "-ESHUTDOWN",
                                            "-ETOOMANYREFS",
                                            "-ETIMEDOUT",
                                            "-ECONNREFUSED",
                                            "-EHOSTDOWN",
                                            "-EHOSTUNREACH",
                                            "-EALREADY",
                                            "-EINPROGRESS",
                                            "-ESTALE",
                                            "-EUCLEAN",
                                            "-ENOTNAM",
                                            "-ENAVAIL",
                                            "-EISNAM",
                                            "-EREMOTEIO",
                                            "-EDQUOT",
                                            "-ENOMEDIUM",
                                            "-EMEDIUMTYPE",
                                            "-ECANCELED",
                                            "-ENOKEY",
                                            "-EKEYEXPIRED",
                                            "-EKEYREVOKED",
                                            "-EKEYREJECTED",
                                            "-EOWNERDEAD",
                                            "-ENOTRECOVERABLE",
                                            "-ERFKILL",
                                            "-EHWPOISON"};
  static constexpr const char *Kernel[] = {"-ERESTARTSYS",
                                           "-ERESTARTNOINTR",
                                           "-ERESTARTNOHAND",
                                           "-ENOIOCTLCMD",
                                           "-ERESTART_RESTARTBLOCK",
                                           "-EPROBE_DEFER",
                                           "-EOPENSTALE",
                                           "-ENOPARAM",
                                           nullptr,
                                           "-EBADHANDLE",
                                           "-ENOTSYNC",
                                           "-EBADCOOKIE",
                                           "-ENOTSUPP",
                                           "-ETOOSMALL",
                                           "-ESERVERFAULT",
                                           "-EBADTYPE",
                                           "-EJUKEBOX",
                                           "-EIOCBQUEUED",
                                           "-ERECALLCONFLICT"};
  if (Error < std::size(Generic))
    return Generic[Error];
  if (Error >= 512 && Error - 512 < std::size(Kernel))
    return Kernel[Error - 512];
  return nullptr;
}

struct Conversion {
  bool Left = false, Zero = false, Alternate = false;
  char Sign = 0, Kind = 0;
  int Width = 0, Precision = -1;
  unsigned Bits = 32;

  llvm::Error parse(llvm::StringRef &Text, NextWord Next, bool I386) {
    while (!Text.empty() && llvm::StringRef("-+ #0").contains(Text.front())) {
      switch (Text.front()) {
      case '-':
        Left = true;
        break;
      case '0':
        Zero = true;
        break;
      case '#':
        Alternate = true;
        break;
      case '+':
        Sign = '+';
        break;
      case ' ':
        if (!Sign)
          Sign = ' ';
        break;
      }
      Text = Text.drop_front();
    }
    auto W = field(Text, Next);
    if (!W)
      return W.takeError();
    Left |= *W < 0;
    Width = *W < 0 ? -*W : *W;
    if (Text.consume_front(".")) {
      auto P = field(Text, Next);
      if (!P)
        return P.takeError();
      Precision = std::max(0, *P);
    }
    if (Text.consume_front("pV")) {
      if (Width || Sign || Left || Zero || Alternate || Precision >= 0 ||
          (!Text.empty() && llvm::isAlnum(Text.front())))
        return failure("unsupported kernel %pV modifier");
      Kind = 'V';
      return llvm::Error::success();
    }
    if (Text.consume_front("pe")) {
      if (!Text.empty() && llvm::isAlnum(Text.front()))
        return failure("unsupported kernel format conversion");
      Kind = 'p';
      return llvm::Error::success();
    }
    if (Text.consume_front("p")) {
      if (Width || Sign || Left || Zero || Alternate || Precision >= 0 ||
          (!Text.empty() && llvm::isAlnum(Text.front())))
        return failure("unsupported kernel format conversion");
      Kind = 'P';
      return llvm::Error::success();
    }
    const auto Unqualified = Text.size();
    if (Text.consume_front("hh"))
      Bits = 8;
    else if (Text.consume_front("h"))
      Bits = 16;
    else if (Text.consume_front("ll"))
      Bits = 64;
    else if (Text.consume_front("l") || Text.consume_front("z") ||
             Text.consume_front("t"))
      Bits = I386 ? 32 : 64;
    const bool Qualified = Text.size() != Unqualified;
    if (Text.empty() || !llvm::StringRef("diuxXocs").contains(Text.front()))
      return failure("unsupported kernel format conversion");
    Kind = Text.front();
    Text = Text.drop_front();
    if ((Kind == 's' || Kind == 'c') && Qualified)
      return failure("wide kernel character formats are unmodeled");
    return llvm::Error::success();
  }

  std::string padded(std::string Value) const {
    if (Value.size() < size_t(Width)) {
      const auto N = Width - Value.size();
      if (Left)
        Value.append(N, ' ');
      else
        Value.insert(0, N, ' ');
    }
    return Value;
  }

  std::string integer(uint64_t Value) const {
    if (Bits != 64)
      Value &= (uint64_t(1) << Bits) - 1;
    std::string Prefix;
    if (Kind == 'd' || Kind == 'i') {
      if (Value & (uint64_t(1) << (Bits - 1))) {
        Prefix = "-";
        Value = uint64_t(0) - Value;
        if (Bits != 64)
          Value &= (uint64_t(1) << Bits) - 1;
      } else if (Sign)
        Prefix = Sign;
    }
    const int Base = Kind == 'o' ? 8 : (Kind == 'x' || Kind == 'X') ? 16 : 10;
    if (Alternate && Base == 16)
      Prefix = Kind == 'x' ? "0x" : "0X";
    if (Alternate && Base == 8 && Value)
      Prefix = "0";
    char Buffer[32];
    const auto Converted =
        std::to_chars(std::begin(Buffer), std::end(Buffer), Value, Base);
    std::string Digits(Buffer, Converted.ptr);
    if (Kind == 'X')
      for (auto &C : Digits)
        C = llvm::toUpper(C);
    const int Fill =
        std::max(Precision, Zero && !Left ? Width - int(Prefix.size()) : 0);
    if (Fill > int(Digits.size()))
      Digits.insert(0, Fill - Digits.size(), '0');
    return padded(Prefix + Digits);
  }
};

// %pV points at a guest struct va_format. Work on a local copy of the
// integer cursors, as va_copy would. The host va_list and floating-point
// register banks have no role in the supported kernel conversions.
struct GuestVAList {
  uint64_t Stack = 0;
  uint64_t Registers = 0;
  unsigned Remaining = 0;

  llvm::Error initialize(ExecutionBackend &CPU, uint64_t Address,
                         uint64_t &Bytes) {
    const auto ISA = CPU.architecture();
    const bool Small = ISA == GuestArchitecture::X86;
    const bool Arm = ISA == GuestArchitecture::AArch64;
    const unsigned Size = Small ? 4 : Arm ? 32 : 24;
    if (!Address || Address % (Small ? 4 : 8) ||
        Address > (Small ? uint64_t(UINT32_MAX) : UINT64_MAX) - (Size - 1))
      return failure("invalid kernel va_list pointer");
    auto S = readKernelPointer(
        CPU, Address + (ISA == GuestArchitecture::X64 ? 8 : 0), Bytes,
        "va_list stack");
    if (!S)
      return S.takeError();
    Stack = *S;
    if (Small)
      return llvm::Error::success();

    auto Cursor = readKernelWord<uint32_t>(CPU, Address + (Arm ? 24 : 0), Bytes,
                                           "va_list GP offset");
    if (!Cursor)
      return Cursor.takeError();
    // AAPCS64 counts up to zero from -64. AMD64 counts up to 48
    // from the start of the register save area.
    int64_t Offset = Arm ? int64_t(int32_t(*Cursor)) : int64_t(*Cursor) - 48;
    if (Offset > 0 || Offset < (Arm ? -64 : -48) || Offset % 8)
      return failure("invalid kernel va_list GP offset");
    if (!Offset)
      return llvm::Error::success();
    auto Base = readKernelWord(CPU, Address + (Arm ? 8 : 16), Bytes,
                               "va_list GP save area");
    if (!Base)
      return Base.takeError();
    if (!*Base || *Base % 8 ||
        (Arm ? *Base <= uint64_t(-Offset) : *Base > UINT64_MAX - 48))
      return failure("invalid kernel va_list GP save area");
    Registers = Arm ? *Base - uint64_t(-Offset) : *Base + *Cursor;
    Remaining = unsigned(-Offset) / 8;
    return llvm::Error::success();
  }

  llvm::Expected<uint64_t> next(ExecutionBackend &CPU, uint64_t &Bytes) {
    const bool Small = CPU.architecture() == GuestArchitecture::X86;
    const unsigned Step = Small ? 4 : 8;
    uint64_t &Cursor = Remaining ? Registers : Stack;
    const uint64_t Max = Small ? uint64_t(UINT32_MAX) : UINT64_MAX;
    if (!Cursor || Cursor % Step || Cursor > Max - (Step - 1))
      return failure("invalid kernel va_list argument address");
    auto Argument = readKernelPointer(CPU, Cursor, Bytes, "va_list argument");
    if (!Argument)
      return Argument.takeError();
    Cursor += Step;
    if (Remaining)
      --Remaining;
    return *Argument;
  }
};

llvm::Expected<std::string>
formatString(KernelServices &Services, ExecutionBackend &CPU, uint64_t Format) {
  auto Text = Services.string(CPU, Format, kLinuxKernelMaxFormatBytes + 1);
  if (!Text)
    return Text.takeError();
  if (Text->size() > kLinuxKernelMaxFormatBytes)
    return failure("kernel format string exceeds limit");
  return std::move(*Text);
}

llvm::Expected<std::string> format(KernelServices &Services,
                                   ExecutionBackend &CPU, llvm::StringRef Text,
                                   NextWord Next, unsigned Depth,
                                   unsigned &Budget) {
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  std::string Output;
  while (!Text.empty()) {
    if (!Text.consume_front("%")) {
      const auto Literal = Text.take_until([](char C) { return C == '%'; });
      Output.append(Literal.data(), Literal.size());
      Text = Text.drop_front(Literal.size());
    } else if (Text.consume_front("%")) {
      Output += '%';
    } else {
      Conversion C;
      if (auto E = C.parse(Text, Next, I386))
        return std::move(E);
      auto Word = Next();
      if (!Word)
        return Word.takeError();
      if (I386 && C.Bits == 64) {
        // long long spans two consecutive little-endian cdecl slots.
        auto High = Next();
        if (!High)
          return High.takeError();
        *Word |= *High << 32;
      }
      if (C.Kind == 'V') {
        if (Depth >= 4)
          return failure("kernel %pV nesting limit exhausted");
        const unsigned Width = I386 ? 4 : 8;
        const uint64_t Max = I386 ? uint64_t(UINT32_MAX) : UINT64_MAX;
        if (!*Word || *Word % Width || *Word > Max - (2 * Width - 1))
          return failure("invalid kernel va_format pointer");
        auto Fmt = readKernelPointer(CPU, *Word, Services.Transferred,
                                     "va_format.fmt");
        if (!Fmt)
          return Fmt.takeError();
        auto VA = readKernelPointer(CPU, *Word + Width, Services.Transferred,
                                    "va_format.va");
        if (!VA)
          return VA.takeError();
        if (!*Fmt)
          return failure("invalid kernel va_format.fmt");
        auto Pattern = formatString(Services, CPU, *Fmt);
        if (!Pattern)
          return Pattern.takeError();
        GuestVAList Args;
        if (auto E = Args.initialize(CPU, *VA, Services.Transferred))
          return std::move(E);
        auto Take = [&]() -> llvm::Expected<uint64_t> {
          if (!Budget)
            return failure("kernel %pV argument limit exhausted");
          --Budget;
          return Args.next(CPU, Services.Transferred);
        };
        auto Body = format(Services, CPU, *Pattern, Take, Depth + 1, Budget);
        if (!Body)
          return Body.takeError();
        Output += *Body;
      } else if (C.Kind == 'P') {
        // The early-boot placeholder is deterministic only when explicitly
        // observed. Never use a host address or invent a pointer identifier.
        if (!Services.DriverPolicy || !Services.DriverPolicy->PointerIDsPending)
          return failure("unsupported kernel format conversion: %p requires "
                         "driver_policy.pointer_ids");
        const uint64_t Max = I386 ? uint64_t(UINT32_MAX) : UINT64_MAX;
        if (!*Word || *Word >= Max - 4094)
          Output += llvm::utohexstr(*Word, true, I386 ? 8 : 16);
        else
          Output += I386 ? "(ptrval)" : "(____ptrval____)";
      } else if (C.Kind == 'p') {
        if (I386)
          *Word = uint64_t(int64_t(int32_t(*Word)));
        // %pe falls back to ordinary %p for non-error pointers. Ordinary
        // pointer hashing is deliberately outside this format grammar.
        if (*Word < uint64_t(-4095))
          return failure("kernel %pe requires an error pointer");
        if (const char *Name = errorPointerName(unsigned(0 - *Word))) {
          llvm::StringRef S(Name);
          if (C.Precision >= 0)
            S = S.take_front(C.Precision);
          Output += C.padded(S.str());
        } else {
          C.Kind = 'd';
          Output += C.integer(*Word);
        }
      } else if (C.Kind == 's') {
        const uint64_t Limit = C.Precision < 0 ? kLinuxKernelMaxFormatBytes + 1
                                               : uint64_t(C.Precision);
        auto String = Services.string(CPU, *Word, Limit);
        if (!String)
          return String.takeError();
        Output += C.padded(std::move(*String));
      } else if (C.Kind == 'c')
        Output += C.padded(std::string(1, char(*Word)));
      else
        Output += C.integer(*Word);
    }
    if (Output.size() > kLinuxKernelMaxFormatBytes)
      return failure("kernel format output budget exhausted");
  }
  return Output;
}

int fixedDeviceLevel(llvm::StringRef Name) {
  if (!Name.consume_front("_dev_") && !Name.consume_front("netdev_"))
    return -1;
  return llvm::StringSwitch<int>(Name)
      .Case("emerg", 0)
      .Case("alert", 1)
      .Case("crit", 2)
      .Case("err", 3)
      .Case("warn", 4)
      .Case("notice", 5)
      .Case("info", 6)
      .Default(-1);
}

llvm::Expected<unsigned> deviceLevel(KernelServices &Services,
                                     ExecutionBackend &CPU,
                                     llvm::StringRef Name, NextWord Next) {
  if (Name == "dev_printk_emit") {
    auto Priority = Next();
    if (!Priority)
      return Priority.takeError();
    if (uint32_t(*Priority) > 7)
      return failure("dev_printk_emit requires a priority from 0 to 7");
    return uint32_t(*Priority);
  }
  if (Name == "_dev_printk" || Name == "netdev_printk") {
    auto Address = Next();
    if (!Address)
      return Address.takeError();
    auto Level = Services.string(CPU, *Address, 3);
    if (!Level)
      return Level.takeError();
    if (Level->size() != 2 || Level->front() != '\1' || Level->back() < '0' ||
        Level->back() > '7')
      return failure("device printk needs a kernel level prefix");
    return Level->back() - '0';
  }
  const int Level = fixedDeviceLevel(Name);
  if (Level < 0)
    return failure("unmodeled kernel import: " + Name);
  return Level;
}
} // namespace

llvm::Expected<uint64_t> KernelVarArgs::operator()() {
  if (Index >= 64)
    return failure("kernel format argument limit exhausted");
  const auto &Info = ABI.info();
  const size_t First =
      Info.Architecture == GuestArchitecture::X86 ? Info.Arguments.size() : 0;
  return ABI.readArgument(CPU, SP, First + Index++);
}

llvm::Expected<std::string> renderNext(KernelServices &Services,
                                       ExecutionBackend &CPU, NextWord Next) {
  auto Fmt = Next();
  if (!Fmt)
    return Fmt.takeError();
  return renderFormat(Services, CPU, *Fmt, Next);
}

llvm::Expected<std::string> renderFormat(KernelServices &Services,
                                         ExecutionBackend &CPU, uint64_t Format,
                                         NextWord Next) {
  auto Text = formatString(Services, CPU, Format);
  if (!Text)
    return Text.takeError();
  unsigned NestedWords = 64;
  return format(Services, CPU, *Text, Next, 0, NestedWords);
}

// Other netdev_* imports (allocation, queues, registration) have their own
// calling conventions. Only select the variadic logging functions here.
bool KernelServices::netDeviceLog(llvm::StringRef Name) {
  return Name == "__dynamic_netdev_dbg" || Name == "netdev_printk" ||
         (Name.starts_with("netdev_") && fixedDeviceLevel(Name) >= 0);
}

llvm::Expected<uint64_t> KernelServices::print(ExecutionBackend &CPU,
                                               const IntegerABI &ABI,
                                               llvm::StringRef Name) {
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  KernelVarArgs Next(CPU, ABI, (*SP)[0]);
  if (Name == "__request_module") {
    auto Wait = Next();
    if (!Wait)
      return Wait.takeError();
    auto Requested = renderNext(*this, CPU, Next);
    if (!Requested)
      return Requested.takeError();
    return ModuleRequests.consume(uint8_t(*Wait), *Requested);
  }
  const bool DRMDevice = Name == "__drm_dev_dbg";
  const bool DRM = Name == "___drm_dbg" || DRMDevice;
  const bool Debug = DRM || Name == "__dynamic_pr_debug" ||
                     Name == "__dynamic_dev_dbg" ||
                     Name == "__dynamic_netdev_dbg";
  const bool Probe = Name == "dev_err_probe" || Name == "dev_warn_probe";
  const bool Network = netDeviceLog(Name);
  const bool Emit = Name == "dev_printk_emit";
  const bool DeviceLog = Emit || Probe || Network ||
                         Name.starts_with("_dev_") ||
                         Name == "__dynamic_dev_dbg";
  const bool Bluetooth = Name.starts_with("bt_");
  const bool Logging =
      Name == "_printk" || Name == "printk" || DeviceLog || Debug || Bluetooth;
  const bool Allocate = Name == "kasprintf" || Name == "devm_kasprintf";
  LogRecord R;
  if (Debug) {
    auto Descriptor = Next();
    if (!Descriptor)
      return Descriptor.takeError();
    if (DRM) {
      // Only the non-dynamic form takes a null descriptor and tests
      // __drm_debug & BIT(category) inside the helper, before formatting.
      if (*Descriptor)
        return failure("dynamic DRM debug descriptors are unsupported");
      if (!DriverPolicy || !DriverPolicy->DRMDebug)
        return failure(Name + " requires driver_policy.drm_debug");
      if (DRMDevice) {
        auto Device = Next();
        if (!Device)
          return Device.takeError();
        R.Device = *Device;
      }
      auto Arg = Next();
      if (!Arg)
        return Arg.takeError();
      uint32_t Category = uint32_t(*Arg);
      if (Category >=
          (ABI.info().Architecture == GuestArchitecture::X86 ? 32u : 64u))
        return failure("invalid DRM debug category");
      if (!(*DriverPolicy->DRMDebug & (uint64_t(1) << Category)))
        return 0;
      if (R.Device && *R.Device > ABI.info().wordMax() - 4095)
        return failure("invalid device pointer in kernel formatting");
      R.DRMCategory = Category;
    } else {
      // The caller's dynamic debug branch has selected the site.
      if (!*Descriptor || *Descriptor > ABI.info().wordMax() - 4095)
        return failure("invalid dynamic debug descriptor");
      R.DebugDescriptor = *Descriptor;
    }
    R.Level = 7;
  } else if (Probe) {
    R.Level = Name == "dev_warn_probe" ? 4 : 3;
  } else if (DeviceLog) {
    auto Level = deviceLevel(*this, CPU, Name, Next);
    if (!Level)
      return Level.takeError();
    R.Level = *Level;
  }
  if (DeviceLog || Name == "devm_kasprintf") {
    auto Device = Next();
    if (!Device)
      return Device.takeError();
    if ((Emit && !*Device) || *Device > ABI.info().wordMax() - 4095)
      return failure("invalid device pointer in kernel formatting");
    if (Network)
      R.NetDevice = *Device;
    else
      R.Device = *Device;
  }
  // Probe helpers are variadic even on i386. They return the original int,
  // including when printk is suppressed. In that case no format is read
  // unless the driver supplied a deferred-probe reason.
  int32_t ProbeError = 0;
  constexpr int32_t Deferred = -517;
  if (Probe) {
    auto Error = Next();
    if (!Error)
      return Error.takeError();
    ProbeError = int32_t(*Error);
    if (ProbeError >= 0 || ProbeError < -4095)
      return failure("device probe requires a negative Linux errno");
    if (ProbeError == -12) {
      // Upstream changed -ENOMEM logging. Vendor backports can differ
      // even at the same release, so require the caller's observation.
      if (!DriverPolicy || !DriverPolicy->ProbeENOMEMLog)
        return failure("device probe requires driver_policy.probe_enomem_log");
      if (!*DriverPolicy->ProbeENOMEMLog)
        return uint64_t(ProbeError);
    }
    if (ProbeError == Deferred) {
      if (!*R.Device)
        return failure("deferred probe requires a device");
      if (!DriverPolicy || !DriverPolicy->ProbeDeferredDebug)
        return failure(
            "device probe requires driver_policy.probe_deferred_debug");
      if (DeferredProbes.size() >= kLinuxKernelMaxLogRecords)
        return failure("deferred probe record budget exhausted");
      R.Level = 7;
    }
  }
  uint64_t Destination = 0, Capacity = 0;
  uint32_t Flags = 0;
  if (Allocate) {
    auto Value = Next();
    if (!Value)
      return Value.takeError();
    Flags = *Value;
  } else if (!Logging) {
    auto Address = Next();
    if (!Address)
      return Address.takeError();
    Destination = *Address;
    if (Name == "sysfs_emit" || Name == "sysfs_emit_at") {
      if (!KernelPageSize)
        return failure("sysfs_emit requires a known kernel_page_size");
      uint32_t At = 0;
      if (Name == "sysfs_emit_at") {
        auto Offset = Next();
        if (!Offset)
          return Offset.takeError();
        At = *Offset;
      }
      // fs/sysfs/file.c checks the original page and signed offset
      // before consuming the format. A negative int also fails this bound.
      if (!Destination || Destination % *KernelPageSize ||
          At >= *KernelPageSize)
        return 0;
      Destination += At;
      Capacity = *KernelPageSize - At;
    } else if (Name == "sprintf")
      Capacity = INT_MAX;
    else {
      auto Size = Next();
      if (!Size)
        return Size.takeError();
      Capacity = *Size;
      if (Capacity > INT_MAX)
        return failure("kernel format size exceeds INT_MAX");
    }
  }
  auto Rendered = renderNext(*this, CPU, Next);
  if (!Rendered)
    return Rendered.takeError();
  if (Allocate)
    return duplicateText(CPU, std::move(*Rendered), Flags, R.Device);
  if (!Logging) {
    const auto Length = Rendered->size();
    const auto Copied = Capacity ? std::min<uint64_t>(Length, Capacity - 1) : 0;
    if (Capacity) {
      Rendered->resize(Copied);
      Rendered->push_back('\0');
      if (auto E =
              store(CPU, Destination, llvm::arrayRefFromStringRef(*Rendered)))
        return std::move(E);
    }
    return Name == "snprintf" ? Length : Copied;
  }
  size_t ProbePrefix = 0;
  if (Probe) {
    if (ProbeError == Deferred && !*DriverPolicy->ProbeDeferredDebug) {
      if (Rendered->size() > kLinuxKernelMaxLogBytes)
        return failure("deferred probe reason exceeds log budget");
      DeferredProbes.push_back({*R.Device, std::move(*Rendered)});
      return uint64_t(ProbeError);
    }
    const char *Symbol = errorPointerName(unsigned(-ProbeError));
    std::string Prefix = "error ";
    Prefix += Symbol ? Symbol : std::to_string(ProbeError);
    Prefix += ": ";
    ProbePrefix = Prefix.size();
    Rendered->insert(0, Prefix);
  }
  if (Bluetooth) {
    R.Level = Name == "bt_err" ? 3 : Name == "bt_warn" ? 4 : 6;
    Rendered->insert(0, "Bluetooth: ");
  }
  if (Log.size() >= kLinuxKernelMaxLogRecords ||
      Rendered->size() > kLinuxKernelMaxLogBytes)
    return failure("kernel log record budget exhausted");
  if (ProbeError == Deferred)
    DeferredProbes.push_back({*R.Device, Rendered->substr(ProbePrefix)});
  llvm::StringRef Body(*Rendered);
  R.Newline = Body.consume_back("\n");
  // dev_printk_emit passes the format directly to vprintk_emit with
  // device metadata. The record is complete even without a trailing LF.
  if (Emit)
    R.Newline = true;
  while ((!DeviceLog || Emit) && !Debug && Body.size() >= 2 &&
         Body[0] == '\1') {
    if (Body[1] == 'c')
      R.Continuation = true;
    else if (Body[1] >= '0' && Body[1] <= '7') {
      if (!R.Level)
        R.Level = Body[1] - '0';
    } else
      break;
    Body = Body.drop_front(2);
  }
  R.Text = Body.str();
  Log.push_back(std::move(R));
  return Probe ? uint64_t(ProbeError) : Body.size();
}
} // namespace neverd::emulation::linux_supervisor
