//===- X86SgxMemory.h - Software EPC and EPCM ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Isolated EPC bytes and post-paging access control for an imported enclave.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TRANSLATE_X86_X86SGXMEMORY_H
#define NEVERD_TRANSLATE_X86_X86SGXMEMORY_H

#include "neverd/support/SHA512.h"
#include "neverd/translate/X86/X86Paging.h"
#include "neverd/translate/X86/X86SgxKeyPlatform.h"

#include "llvm/Support/SHA256.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace neverd::analysis::detail {
class X86SgxExecution;
class X86SgxPagingCipher;
} // namespace neverd::analysis::detail

namespace neverd::translate {

enum class X86SgxPageType : uint8_t {
  Regular,
  TCS,
  SECS,
  VersionArray,
  Trimmed,
  ShadowFirst,
  ShadowRest
};

constexpr bool x86SgxShadowPage(X86SgxPageType T) {
  return T == X86SgxPageType::ShadowFirst || T == X86SgxPageType::ShadowRest;
}

struct X86SgxLaunchIdentity {
  std::array<uint8_t, 16> FamilyID, ExtendedProductID;
  std::optional<X86SgxMeasurements384> WideMeasurements{};
};

struct X86SgxPage {
  static constexpr unsigned Size = 4096;
  uint64_t Physical = 0;
  uint64_t Linear = 0;
  uint64_t OwnerSECS = 0;
  X86SgxPageType Type = X86SgxPageType::Regular;
  MemoryPermission Permissions = MemoryPermission::None;
  bool Valid = true;
  bool Blocked = false;
  bool Pending = false;
  bool Modified = false;
  std::array<uint8_t, Size> Bytes{};
  /// EPCM.PR from a permission restriction. Tracking is the page's imported
  /// epoch observation for EACCEPT in this serialized processor model.
  bool PermissionRestricted = false;
  std::optional<bool> TrackingComplete{};
  std::optional<X86SgxLaunchIdentity> Launch{};
  /// Private identifier of a resident SECS in the software paging domain.
  uint64_t EnclaveID = 0;
};

/// Architectural standard-format components whose size is fixed for this CPU
/// profile. The offset comes from CPUID.(0DH,i).EBX on the selected processor.
struct X86SgxXSaveComponent {
  unsigned Bit;
  uint32_t Offset, Size;
  constexpr uint64_t mask() const { return uint64_t{1} << Bit; }
};

/// Intel ISE 319433-063 gives a 768-byte EREPORT2 store in its operation
/// and a zero reserved tail in its 1024-byte layout. Bind the processor's
/// observed write footprint before publishing a successful report.
enum class X86SgxReport2Write { Payload768, ZeroReservedTail };

/// ISE 319433-063 uses 192 bytes in EREPORT2's operation and documents
/// interoperability with EVERIFYREPORT2, which authenticates 224 bytes.
enum class X86SgxReport2MACCoverage { Operation192, Verifiable224 };

/// SDM 093 specifies a page-aligned operand and the current CPUSVN. The
/// earlier TDX CPU specification 343754-002 accepts 256-byte alignment and
/// validates the report header and supported CPUSVN. CPUID reports neither
/// distinction.
enum class X86SgxVerifyReport2Profile { Unbound, SDM093, TDX002 };

/// SDM 093's EVERIFYREPORT2 operation writes status flags, while its Flags
/// Affected entry preserves them. Bind the observable choice for this CPU.
enum class X86SgxVerifyReport2Flags { SetStatus, Preserve };

/// CPUID.(12H,1):EAX[10] selects the AEX notification attribute.
/// CPUID.(12H,0):EAX[11] separately selects ENCLU[EDECCSSA].
struct X86SgxFeatures {
  bool AEXNotify = false;
  bool DecrementSSA = false;
  /// Additional attributes permitted in initialized SECS, CPUID.(12H,1):EAX.
  bool ProvisionKey = false;
  bool InitTokenKey = false;
  bool KeySeparationAndSharing = false;
  /// CPUID.(12H,0):EAX[1]. Dynamic page operations on the imported EPCM.
  bool SGX2 = false;
  /// CPUID.(12H,0):EAX[12] and CPUID.(12H,1):EAX[11], respectively.
  bool SGX256 = false;
  bool SHA384Measurements = false;
  /// ISE 319433-063 both includes and clears the CET bitmap field in ECREATE.
  /// Bind the observed choice when the SECS has a nonzero offset.
  std::optional<bool> MeasureLegacyBitmap{};
  /// Explicit CPU bindings for the conflicting EEXTEND operation and
  /// SIGSTRUCT table in ISE 319433-063, sections 7.5.3 and 7.8.
  bool SHA384Extend128 = false, SHA384SignatureHash48 = false;
  std::optional<X86SgxReport2Write> Report2Write{};
  std::optional<X86SgxReport2MACCoverage> Report2MACCoverage{};
  /// CPUID.(12H,0):EAX[7]. An empty value means this CPU lacks the leaf.
  std::optional<X86SgxVerifyReport2Profile> VerifyReport2{};
  std::optional<X86SgxVerifyReport2Flags> VerifyReport2Flags{};

  /// CPUID.12H.0:EDX[15:8] and CPUID.12H.1:ECX, for ECREATE.
  std::optional<uint8_t> MaxEnclaveSize64{};
  uint64_t SupportedXFRM = 3;
  /// CPUID.(0DH,9):EBX for the 8-byte standard PKRU component.
  std::optional<uint32_t> PKRUOffset{};
  /// CPUID.D standard offsets for MPX, AVX-512, AMX palette 1 and APX EGPRs.
  std::map<unsigned, uint32_t> XSaveOffsets{};
  std::vector<X86SgxXSaveComponent> xsaveComponents() const;
  uint64_t boundXFRM() const;
  uint64_t xsaveExtent(uint64_t Mask) const;
  static constexpr uint64_t MPX = 0x18, AVX512 = 0xe0, AMX = 0x60000;
  static bool validXFRM(uint64_t Mask);
  /// CPUID.(12H,0):EBX[1], control protection EXINFO reporting.
  bool CPInfo = false;
  /// Enclave CET (CPUID.12H.1:EAX[6]) with the respective CPUID.7 features.
  bool ShadowStack = false, IndirectBranchTracking = false;
  uint8_t cetMask() const {
    return (ShadowStack ? 3 : 0) | (IndirectBranchTracking ? 0x3c : 0);
  }
  /// Value of IA32_SGXLEPUBKEYHASH[0..3] at launch.
  std::optional<std::array<uint8_t, 32>> LaunchKeyHash{};
  /// IA32_SGXLEPUBKEYHASH[4..5], and IA32_SGXLECONFIG[0] on a wide-key CPU.
  std::optional<std::array<uint8_t, 16>> LaunchKeyHashHigh{};
  std::optional<bool> LaunchToken256{};
  uint32_t miscMask() const { return 1u | (CPInfo ? 2u : 0u); }

  static constexpr uint64_t Provision = 1u << 4, InitToken = 1u << 5,
                            CET = 1u << 6, KSS = 1u << 7, Notify = 1u << 10,
                            SHA384 = 1u << 11;
  uint64_t allowedAttributes() const {
    return 7 | (cetMask() ? CET : 0) | (ProvisionKey ? Provision : 0) |
           (InitTokenKey ? InitToken : 0) |
           (KeySeparationAndSharing ? KSS : 0) | (AEXNotify ? Notify : 0) |
           (SHA384Measurements ? SHA384 : 0);
  }
};

struct X86SgxCETState {
  uint64_t UserCET = 0, SSP = 0;
  static constexpr uint64_t Shadow = 1, IBT = 4, Legacy = 8, NoTrack = 16,
                            SuppressDisable = 32, Suppress = 1u << 10,
                            Tracker = 1u << 11;
  bool operator==(const X86SgxCETState &) const = default;
};

/// Per-logical-processor MSRs shared by ordinary x64 event entry and IRET.
/// They remain outside the user CET state swapped by SGX transitions.
struct X86SystemCETState {
  uint64_t SupervisorCET = 0;
  std::array<uint64_t, 4> PrivilegeSSP{};
  uint64_t InterruptSSPTable = 0;
  bool operator==(const X86SystemCETState &) const = default;
};

struct X86SgxEnclave {
  uint64_t SECS = 0;
  uint64_t Base = 0;
  uint64_t Size = 0;
  bool contains(uint64_t Address) const {
    return Address >= Base && Address - Base < Size;
  }
};

/// Confined software profile for ordinary SGX data/fetch accesses. EPC pages
/// have private backing, so page walkers can never consume enclave bytes as
/// ordinary physical RAM. For non-enclave EPC accesses this processor profile
/// returns all ones and discards stores (Intel SDM vol. 3D, sections 38.1-5).
class X86SgxMemory final {
public:
  X86SgxMemory() = default;
  X86SgxMemory(const X86SgxMemory &) = delete;
  X86SgxMemory &operator=(const X86SgxMemory &) = delete;
  static llvm::Expected<std::unique_ptr<X86SgxMemory>>
  create(std::vector<X86SgxPage> Pages,
         std::optional<X86SgxEnclave> Active = {});
  static llvm::Expected<std::unique_ptr<X86SgxMemory>>
  create(std::vector<X86SgxPage> Pages, std::optional<X86SgxEnclave> Active,
         X86SgxFeatures Features);
  /// Attach an idle logical processor to the same EPC. Each processor has its
  /// own thread, CET and extended registers. The caller serializes their steps.
  std::unique_ptr<X86SgxMemory> createLogicalProcessor() const;
  llvm::Error validateBacking(const GuestState &RAM,
                              const X86PagingFeatures &Features) const;
  /// Bind the legacy x87 area of a standard 64-bit XSAVE image. The live CPU
  /// bank owns MXCSR and the vector registers. CPUID.D describes additional
  /// components selected by the outside XCR0 and the enclave XFRM.
  llvm::Error bindX87(std::array<uint8_t, 160> Image, uint64_t XCR0);
  /// Import a live MPX, opmask, AMX or APX component in XSAVE byte order.
  /// ZMM lanes and PKRU use the continuation and paging banks respectively.
  llvm::Error bindXStateComponent(unsigned Bit, llvm::ArrayRef<uint8_t> Image);
  llvm::ArrayRef<uint8_t> xstateComponent(unsigned Bit) const;
  const std::optional<std::array<uint8_t, 160>> &x87() const { return X87; }
  const std::optional<X86SgxEnclave> &active() const { return Active; }
  static constexpr uint64_t PKRUComponent = uint64_t{1} << 9;
  uint64_t xcr0() const {
    return Running && Running->SwitchXCR0 ? Running->XFRM : OutsideXCR0;
  }
  llvm::Error bindActive(std::optional<X86SgxEnclave> Enclave);
  void bindKeyPlatform(std::shared_ptr<const X86SgxKeyPlatform> Platform);
  /// Publish an external tracking observation for the current restriction
  /// or type change. The platform supplies completion of the enclave shootdown.
  llvm::Error bindPageTracking(uint64_t Physical, uint64_t OwnerSECS,
                               bool Complete);
  /// Finalize a copy of the currently measured build transcript.
  std::optional<std::array<uint8_t, 32>>
  buildingMeasurement(uint64_t SECS) const;
  std::optional<std::vector<uint8_t>>
  buildingMeasurementBytes(uint64_t SECS) const;
  /// Bind the live SSP and user MSR, optionally supplying the system MSRs.
  llvm::Error bindCET(X86SgxCETState State);
  llvm::Error bindCET(X86SgxCETState State, X86SystemCETState System);
  const std::optional<X86SgxCETState> &cet() const { return CET; }
  const X86SystemCETState &systemCET() const { return SystemCET; }
  bool ordinaryIDTAvailable() const {
    return (Running ? Running->OutsideCET : CET).has_value();
  }
  uint64_t cetControl(unsigned CPL) const {
    return CPL == 3 ? CET->UserCET : SystemCET.SupervisorCET;
  }
  bool hasRunningThread() const { return Running.has_value(); }
  uint64_t generation() const { return Generation + Package->Generation; }
  bool enabled() const { return Enabled; }
  bool suppressesEnclaveDebug() const {
    return Running && !Running->DebugOptIn;
  }
  bool instructionBreakpointsAt(uint64_t Address) const {
    return !Running || (Running->DebugOptIn && Active->contains(Address));
  }
  /// Disable enclave instructions until the platform installs a reset EPC bank.
  void disableAfterMachineCheck();

private:
  friend class X86PagedMemory;
  friend class neverd::analysis::detail::X86SgxExecution;
  enum class Target { RAM, Private, AbortPage };
  struct Access {
    Target Destination = Target::RAM;
    uint8_t *Bytes = nullptr;
    std::optional<X86MemoryException> Exception;
  };
  Access resolve(const X86LinearAccess &Request, const X86PagingState &Controls,
                 uint64_t Physical);
  struct BuildHash {
    explicit BuildHash(bool Wide);
    std::variant<llvm::SHA256, SHA512> Hash;
    bool wide() const { return std::holds_alternative<SHA512>(Hash); }
    void update(llvm::ArrayRef<uint8_t> Bytes);
    void updateHeader(const std::array<uint8_t, 64> &Block);
    std::vector<uint8_t> result() const;
  };
  struct EvictedSECS {
    uint64_t EnclaveID;
    std::optional<BuildHash> Measurement;
    std::optional<X86SgxLaunchIdentity> Launch;
  };
  // ETRACK releases the package reference to an entry epoch. The epoch then
  // survives exactly as long as a processor that entered it is still inside.
  struct EntryEpoch {};
  struct TrackingEpochs {
    std::shared_ptr<EntryEpoch> Current = std::make_shared<EntryEpoch>();
    std::weak_ptr<EntryEpoch> Previous;
  };
  struct SharedEPC {
    std::map<uint64_t, X86SgxPage> Pages;
    std::map<uint64_t, BuildHash> Measurements;
    std::map<uint64_t, EvictedSECS> EvictedRoots;
    std::shared_ptr<const analysis::detail::X86SgxPagingCipher> PagingCipher;
    std::shared_ptr<const X86SgxKeyPlatform> Keys;
    std::map<uint64_t, TrackingEpochs> Epochs;
    std::map<uint64_t, std::weak_ptr<EntryEpoch>> PageEpochs;
    std::map<uint64_t, std::shared_ptr<EntryEpoch>> ActiveTCS;
    uint64_t NextVersion = 1, NextEnclaveID = 1, Generation = 0;
  };
  explicit X86SgxMemory(std::shared_ptr<SharedEPC> Shared)
      : Package(std::move(Shared)) {}
  std::shared_ptr<SharedEPC> Package = std::make_shared<SharedEPC>();
  std::shared_ptr<EntryEpoch> JoinedEpoch;
  void setActive(std::optional<X86SgxEnclave> Enclave);
  bool hasActiveProcessor(uint64_t SECS) const;
  bool startTracking(uint64_t SECS);
  void requireTracking(X86SgxPage &Page);
  std::optional<bool> trackingComplete(const X86SgxPage &Page) const;
  std::optional<X86SgxEnclave> Active;
  struct SavedSegment {
    uint64_t Base;
    uint32_t Limit;
    uint16_t Selector, Attributes;
  };
  struct Thread {
    uint64_t TCS, TCSLinear, XSavePage, GprPage, AEP, XFRM;
    SavedSegment FS, GS;
    uint8_t Unusable;
    bool OutsideTF, SwitchXCR0, DebugOptIn;
    std::optional<uint64_t> PKRUPhysical{};
    std::optional<uint64_t> CETSaveAddress{};
    std::optional<X86SgxCETState> OutsideCET{};
    std::map<uint32_t, uint64_t> ExtendedPages{};
  };
  std::optional<Thread> Running;
  std::optional<X86SgxCETState> CET;
  X86SystemCETState SystemCET;
  std::optional<std::array<uint8_t, 160>> X87;
  std::map<unsigned, std::vector<uint8_t>> ExtendedRegisters;
  static bool validXStateImage(unsigned Bit, llvm::ArrayRef<uint8_t> Image);
  X86SgxFeatures Features;
  bool Enabled = true;
  uint64_t OutsideXCR0 = 0;
  uint64_t Generation = 0;
};

} // namespace neverd::translate

#endif // NEVERD_TRANSLATE_X86_X86SGXMEMORY_H
