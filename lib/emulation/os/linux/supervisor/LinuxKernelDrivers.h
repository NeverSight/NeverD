//===- LinuxKernelDrivers.h - Module registration observations -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELDRIVERS_H
#define NEVERD_EMULATION_LINUXKERNELDRIVERS_H

#include "neverd/emulation/IntegerABI.h"

#include "llvm/ADT/Twine.h"
#include "llvm/Support/JSON.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace neverd::modules {
class ModuleImage;
}
namespace neverd::emulation::linux_supervisor {
struct KernelImports;
struct KernelLayout;
struct KernelServices;

/// Explicit, instance-local answers to module startup queries. Absent
/// fields never inherit the host's boot options or logging settings.
struct KernelDriverPolicy {
  std::optional<bool> USBDisabled, FirmwareDriversOnly, HyperVInitialized;
  std::optional<bool> ProbeENOMEMLog, ProbeDeferredDebug;
  std::optional<bool> ACPIResourcesEnforced;
  struct BacklightSelection {
    unsigned Type;
    std::optional<bool> AutoDetect;
  };
  std::optional<BacklightSelection> ACPIBacklight;
  std::optional<uint64_t> DRMDebug;
  struct TaintPolicy {
    // Common Linux 6.1 flag indices 0..18. Lockdep is not modeled.
    static constexpr unsigned Count = 19;
    uint32_t Initial, PanicMask, Mask;
    bool Panicked = false;
  };
  std::optional<TaintPolicy> Taint;

  struct SoftIRQ {
    unsigned Offset = 0, LockOffset = 0;
    std::optional<uint64_t> PerCPUOffset;
    uint64_t Counter = 0, Enables = 0, Disables = 0;
    std::shared_ptr<uint64_t> CurrentTask;
    llvm::Expected<uint32_t> next(KernelServices &, ExecutionBackend &,
                                  bool Enable, uint32_t Count) const;
    llvm::Error update(KernelServices &Services, ExecutionBackend &CPU,
                       bool Enable, uint32_t Count);
  };
  std::optional<SoftIRQ> BottomHalves;

  std::optional<bool> DebugFSBoolULongDentry;
  bool DebugFSOff = false, NoReschedule = false, NoPCIDevices = false;
  bool NoNetworkDevices = false, NoACPIDevices = false;
  bool NoACPITables = false, ACPIResourceChecksOff = false;
  bool NoRCUCallbacks = false, NoMMUNotifierCallbacks = false;
  bool NoVGASwitcheroo = false;
  bool ExpireCompletionTimeouts = false;
  bool PointerIDsPending = false;
  uint64_t ExpiredCompletions = 0;
  struct SysfsLink {
    std::string Parent, Name;
    bool Present;
    uint64_t Address = 0, Attempts = 0;
  };
  std::vector<SysfsLink> SysfsLinks;
  std::map<std::string, uint64_t> MissingSymbols;
  struct LockdownResult {
    std::optional<int> Status;
    uint64_t Checks = 0;
  };
  LockdownResult DeviceMemory, ModuleParameters;
  /// Absent means no observations. An explicit empty set answers false.
  std::optional<std::set<std::string>> WMIGuids;
  std::set<uint64_t> IdleQueues;
  std::optional<uint64_t> CXLBusQueue;
  bool CXLEinjOff = false;
  struct IdleTimer {
    std::string Symbol;
    uint64_t Offset, Size, Address = 0, Checks = 0;
  };
  std::vector<IdleTimer> IdleTimers;
  static bool deletesTimer(llvm::StringRef Name) {
    return Name == "timer_delete_sync" || Name == "del_timer_sync";
  }
  llvm::Error bindTimers(const modules::ModuleImage &Module,
                         const KernelLayout &Layout,
                         const KernelServices &Services);
  llvm::Expected<uint64_t> deleteIdleTimer(ExecutionBackend &CPU,
                                           uint64_t Address,
                                           uint64_t &Transferred);

  static llvm::Expected<KernelDriverPolicy>
  decode(const llvm::json::Value &Input);
  llvm::json::Object report() const;
};

/// Short-lived view of relocated images whose entry points run in this
/// execution. An unqualified symbol always belongs to the primary module.
struct KernelDriverModules {
  struct Source {
    const modules::ModuleImage &Image;
    const KernelLayout &Layout;
  };
  Source Primary;
  std::map<std::string, Source> Managed;

  const Source *lookup(const std::string &Dependency) const {
    if (Dependency.empty())
      return &Primary;
    auto I = Managed.find(Dependency);
    return I == Managed.end() ? nullptr : &I->second;
  }
};

/// Ordered driver and device registrations made by a module and its
/// dependencies. Objects are identified by their addresses in the relocated
/// module.
class KernelDrivers {
public:
  bool empty() const { return Records.empty(); }
  uint64_t reservedBytes() const { return ViewBytes; }
  // One suspended import may call back into the module. CPU callbacks
  // can consume later registrations, so retain their original index.
  struct DriverCall {
    enum Kind {
      IDSetup,
      CPUStartup,
      CPUTeardown,
      ClassRelease,
      NetInit,
      NetExit,
      NetSetup
    } Action;
    bool perNet() const { return Action == NetInit || Action == NetExit; }
    uint64_t Entry, Argument;
    size_t Index;
  };
  const std::optional<DriverCall> &pendingCall() const { return PendingCall; }
  llvm::Error finishCall(KernelServices &Services, ExecutionBackend &CPU,
                         const IntegerABI &ABI);
  static llvm::Expected<KernelDrivers> decode(const llvm::json::Value &Input);
  static bool supportsI386Helper(llvm::StringRef Name);
  static bool waitsForQueue(llvm::StringRef Name) {
    return Name == "flush_workqueue" || Name == "__flush_workqueue" ||
           Name == "drain_workqueue";
  }
  llvm::Error declareLinkedBuses(const modules::ModuleImage &Module,
                                 KernelImports &Imports) const;
  llvm::Error bind(const KernelDriverModules &Modules,
                   const std::optional<KernelDriverPolicy> &Policy,
                   unsigned MappingBits);
  llvm::json::Object report() const;
  bool overlaps(uint64_t Address, uint64_t Size) const;
  llvm::Expected<const KernelDriverModules::Source *>
  perNetTimerOwner(const KernelDriverModules &Modules, unsigned Offset,
                   unsigned Size) const;
  /// An explicitly allocated queue must be live when a work item uses it.
  /// The lifetime of an external queue belongs to its provider.
  bool queueAvailable(uint64_t Queue) const;

  /// Return false only for an unrelated import. On a mismatch leave every
  /// pending observation and previously registered driver in place.
  llvm::Expected<bool> handle(KernelServices &Services, ExecutionBackend &CPU,
                              const IntegerABI &ABI, llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args);

private:
  static constexpr size_t MaxRegistrations = 64;
  struct IORegion {
    uint64_t Handle;
    uint32_t Start, Length, Flags;
    unsigned Bits = 0;
  };
  struct Directory {
    uint64_t Parent, Handle;
    std::optional<size_t> ParentIndex;
    uint32_t References = 0;
    bool Detached = false;
    struct NetFile {
      std::string Show;
      uint64_t Address, Data;
      unsigned Mode;
    };
    std::optional<NetFile> File = std::nullopt;
  };
  struct NetDevice {
    struct Layout {
      unsigned Size, OpsSize;
      unsigned Name, Flags, Private, Ops, Index, Hard, MTU, MinMTU, MaxMTU,
          Type, MinHeader, Assignment, Header, Length, Address, Broadcast, TX,
          RealTX, RX, RealRX, QueueLength, State, AutoFree, Destructor,
          Namespace, Shadow;
      llvm::Error decode(const llvm::json::Object &O);
    } L{};
    enum Phase {
      Declared,
      SettingUp,
      Allocated,
      Named,
      Registered,
      Rejected,
      Freed
    } State = Declared;
    std::string Setup, Operations, Transmit, ResolvedName;
    uint64_t Function = 0, Ops = 0, TransmitAddress = 0, HeaderOps = 0, Net = 0;
    uint64_t SetMAC = 0, Validate = 0, AddressBytes = 0;
    unsigned Unit = 0, Index = 0, Error = 0;
    bool Locked = false, Ethernet = false, HasAddress = false;
    std::vector<uint8_t> Image;
    std::array<uint8_t, 32> Hardware{};
    llvm::Error checkOps(KernelServices &S, ExecutionBackend &CPU) const;
    llvm::Error checkDevice(KernelServices &S, ExecutionBackend &CPU,
                            uint64_t Device) const;
    void report(llvm::json::Object &O) const;
  };

  struct PerNet {
    std::string Init, Exit, IDSymbol;
    uint64_t InitAddress = 0, ExitAddress = 0, IDAddress = 0, Net = 0;
    uint64_t Head = 0, Data = 0, ProcNet = 0;
    unsigned NetSize = 0, ProcNetOffset = 0;
    unsigned ID = 0, PrivateSize = 0, GenOffset = 0;
    bool Subsystem = false, RtnlLocked = false;
    uint64_t RtnlPairs = 0;
    uint64_t generic() const { return Head && ID ? Head + 16 : 0; }
    void report(llvm::json::Object &O) const;
  };

  struct EmptyHashTable {
    std::string Parameters;
    uint64_t ParamAddress = 0, Hash = 0, Worker = 0, Table = 0;
    uint32_t Buckets = 0, Seed = 0;
    unsigned WorkSize = 0, WorkShift = 0;
    // Keep only the published header. Reconstruct the empty bucket table
    // at destruction and reject a change to either before releasing it.
    std::vector<uint8_t> Header;
    void report(llvm::json::Object &O) const;
  };

  struct SlabCache {
    uint64_t Handle;
    uint32_t Size, Alignment, Flags;
    // Absent selects the five-argument ABI. Zero denotes a null args pointer.
    std::optional<uint32_t> ArgsSize;
    uint64_t Allocations = 0, Frees = 0;
    std::set<uint64_t> Live;
  };
  static constexpr size_t MaxNameBytes = 512;
  // A named fwnode owns a handle. A hierarchy holds a reference to a
  // previously allocated node and keeps its private allocation live.
  struct IRQController {
    uint64_t Handle = 0, Node = 0, Host = 0;
    uint32_t Count = 0, HostSize = 0;
    struct Method {
      std::string Symbol;
      uint64_t Address = 0;
    } Methods[3];
    bool isDomain() const { return Node != 0; }
    static constexpr const char *Names[] = {"alloc", "free", "activate"};
  };

  struct IRQAction {
    uint32_t IRQ = 0, Flags = 0;
    uint64_t Device = 0, DevID = 0, NameAddress = 0;
    std::string DevIDSymbol;
    IRQController::Method Handler, Thread;
    void report(llvm::json::Object &O) const;
  };

  // The handle represents one guest reference. Event selection only
  // consumes explicit observations. No tracing backend is attached.
  struct TraceInstance {
    uint64_t Handle = 0;
    // Absent for the one-argument API. Empty for a null second argument.
    std::optional<std::string> Systems;
    struct Change {
      std::string System, Event;
      bool Enable;
      unsigned Error;
    };
    std::vector<Change> Changes;
    size_t Consumed = 0;
    void report(llvm::json::Object &O) const;
  };

  struct Workqueue {
    uint64_t Handle;
    uint32_t Flags, MaxActive;
  };
  struct BlockDevice {
    uint32_t Requested, Assigned;
    uint32_t majorNumber() const { return Requested ? Requested : Assigned; }
  };
  // The allocation reference lasts until put or unregister. Its handle is
  // opaque except for the explicit name or post-add byte observation.
  struct PlatformDevice {
    uint64_t Handle = 0, ViewPage = 0;
    std::vector<uint8_t> AddedPrefix;
    llvm::Error mapView(ExecutionBackend &CPU, llvm::StringRef Name) const;
    int32_t ID = 0;
    std::string Resources;
    struct PortRange {
      uint32_t Start, Length;
      std::optional<std::string> Name;
    };
    std::vector<PortRange> Ports;
    std::vector<uint8_t> Data;
    uint32_t DataError = 0;
    bool DataCalled = false;
    llvm::Error checkPorts(KernelServices &Services, ExecutionBackend &CPU,
                           uint64_t Address) const;
    uint32_t Count = 0, ResourceSize = 0, ResourceError = 0, AddError = 0;
    bool Full = false, ResourcesCalled = false, AddCalled = false,
         Deleted = false;
  };
  // Static devices are unregistered individually. A table of platform
  // drivers is unregistered as a unit in reverse order.
  struct PlatformGroup {
    struct Member {
      std::string Symbol;
      uint64_t Address = 0, Size = 0;
      unsigned Released = 0;
    };
    bool Drivers = false;
    std::vector<Member> Members;
    unsigned Removed = 0;
  };
  struct CharacterDevice {
    // Registration with file_operations and reservation of numbers alone
    // share the same namespace. Only alloc_chrdev_region writes dev_t.
    std::string Operations, Output;
    uint32_t Major = 0, Assigned = 0, Minor = 0, Count = 0;
    uint64_t OutputAddress = 0;
    uint32_t majorNumber() const { return Major ? Major : Assigned; }
    uint32_t device() const { return (majorNumber() << 20) | Minor; }
    bool region() const { return Operations.empty(); }
  };
  struct DeviceClass {
    uint32_t Bytes = 0;
    uint64_t Name = 0, Release = 0, Private = 0, DeviceKObj = 0;
    bool legacy() const { return Bytes == 120 || Bytes == 152; }
    unsigned releaseOffset() const { return legacy() ? 56 : 40; }
  };
  // The module allocated this class. Its
  // release callback owns the final kfree after class_unregister.
  struct HeapClass : DeviceClass {
    std::string ClassRelease, DevRelease;
    uint64_t DevFunction = 0;
    llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t Address, llvm::StringRef Label, bool Removing);
  };
  struct ClassDevice {
    unsigned ClassIndex;
    uint32_t Number;
    uint64_t Handle;
  };
  struct HotplugState {
    std::string Startup, Teardown;
    uint64_t Start = 0, Stop = 0;
    uint32_t State = 0, End = 0, Assigned = 0;
    bool MultiInstance = true;
    bool OnlineCPU0 = false;
    std::optional<int32_t> StartupStatus, TeardownStatus;
    uint32_t stateNumber() const { return Assigned ? Assigned : State; }
    void report(llvm::json::Object &O) const;
  };
  struct TTYAllocation {
    enum class Layout { Magic, Short, Enum };
    Layout Format;
    uint32_t Lines, Flags;
    bool I386 = false;
    bool Installed = false;
    llvm::StringRef layoutName() const;
  };
  struct TTYRegistration {
    std::string DriverName, Operations;
    uint64_t Ops = 0;
    uint32_t Major = 0, Assigned = 0, Minor = 0, Lines = 0;
    uint32_t majorNumber() const { return Major ? Major : Assigned; }
  };
  // usb_serial_register_drivers receives a NULL-terminated array. Preserve
  // module symbol identity for each element, including the table of IDs.
  struct USBGroup {
    struct Member {
      std::string Symbol;
      uint64_t Address = 0, Size = 0;
    };
    std::string Name, IDs;
    std::vector<Member> Drivers;
    uint64_t Table = 0;
  };
  struct USBHeap {
    bool Attached = false;
  };
  struct USBChild {
    std::string Bus, Attribute;
    uint64_t BusAddress = 0, AttributeAddress = 0, Parent = 0, ParentOffset = 0;
    bool Removed = false;
  };
  struct NotifierBlock {
    // Each network notifier kind uses its own chain without a bus argument.
    std::string Bus, Callback;
    uint64_t BusAddress = 0, Function = 0;
    llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t BusArg, uint64_t Address) const;
  };
  struct CANProtocol {
    uint32_t SocketType = 0;
    std::string Operations, Transport, Name;
    uint64_t OpsAddress = 0, OpsSize = 0, Address = 0, Size = 0;
  };
  struct SearchCallback {
    llvm::StringRef Field;
    std::string Symbol;
    uint64_t Address = 0;
  };
  struct Protocol {
    uint32_t Number = 0;
    std::string Callback, Name;
    uint64_t Function = 0;
    bool AllocateSlab = false;
    std::optional<CANProtocol> CAN;
    std::vector<SearchCallback> Search;
    llvm::Error decode(llvm::StringRef Kind, llvm::StringRef Key,
                       const llvm::json::Object &O);
    void report(llvm::json::Object &O, llvm::StringRef Kind,
                llvm::StringRef Key, bool Called) const;
  };
  // A driver_attribute lives in the module and belongs to the embedded
  // device_driver of an already registered pci_driver.
  struct DriverFile {
    std::string PCI, Name, Show, Store;
    uint64_t Parent = 0, Offset = 0, ShowFunction = 0, StoreFunction = 0;
    uint32_t Mode = 0;
    llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t ParentArg, uint64_t Address,
                      uint64_t Size) const;
  };
  struct BinaryAttribute {
    std::string ParentSymbol, Name, ReadCallback;
    uint64_t ParentSlot = 0, Function = 0, Parent = 0, Bytes = 0, Data = 0;
    llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t ParentArg, uint64_t Address, uint64_t Size,
                      bool Removing);
  };
  struct SimpleTrigger {
    std::string Name;
    uint64_t Handle;
  };
  struct UART {
    std::string Driver, Device;
    uint32_t Major = 0, Minor = 0, Lines = 0;
    uint64_t State = 0, TTY = 0;
    llvm::Error decode(const llvm::json::Object &O,
                       const KernelDrivers &Drivers, unsigned Error);
    llvm::Error bind(uint64_t Size, unsigned Width) const;
    bool overlaps(const UART &Other) const;
    llvm::Error update(KernelServices &Services, ExecutionBackend &CPU,
                       uint64_t Address, uint64_t Owner, bool Removing) const;
    void report(llvm::json::Object &O) const;
  };
  struct GenlFamily {
    std::string Name;
    std::vector<std::string> Groups;
    uint32_t Version = 0, ID = 0, FirstGroup = 0;
    unsigned ModuleOffset = 0, GroupSize = 0;
    unsigned NameOffset = 0, IDOffset = 0, FirstOffset = 0;
    bool SocketPrivate = false;
    llvm::Error decode(const llvm::json::Object &O, unsigned Error);
    llvm::Error bind(uint64_t Size, unsigned WordSize);
    bool overlaps(const GenlFamily &Other) const;
    llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t Address, uint64_t Owner, bool Removing) const;
    llvm::Error publish(KernelServices &Services, ExecutionBackend &CPU,
                        uint64_t Address) const;
    void report(llvm::json::Object &O) const;
  };
  struct Record {
    std::string Kind, Symbol, ModuleName, Dependency;
    uint64_t RegistrationOwner = 0;
    llvm::Error readDependency(const llvm::json::Object &O);
    struct DeviceDriver {
      std::string Name, Bus;
      uint64_t BusAddress = 0;
      llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                        uint64_t Address, uint64_t Owner) const;
    };
    std::optional<DeviceDriver> Device;
    std::optional<GenlFamily> Family;
    std::optional<SimpleTrigger> Trigger;
    struct TargetFabric {
      std::string Name, Alias;
      llvm::Error check(KernelServices &Services, ExecutionBackend &CPU,
                        uint64_t Address, uint64_t Owner) const;
    };
    std::optional<TargetFabric> Fabric;
    std::optional<UART> Serial;
    std::optional<HeapClass> DynamicClass;
    std::optional<Protocol> Selector;
    std::optional<BinaryAttribute> Attribute;
    std::optional<DriverFile> File;
    llvm::Error checkProtocol(KernelServices &Services, ExecutionBackend &CPU,
                              uint64_t Module) const;
    std::optional<NotifierBlock> Notifier;
    uint64_t Address = 0, Size = 0, DriverOffset = 0, OwnerOffset = 0,
             LockKey = 0;
    unsigned Error = 0, Released = 0;
    bool NullOwner = false;
    bool WarnAfterError = false, UnregisterWarned = false;
    struct EmptyDeviceWalk {
      std::string Callback;
      uint64_t Offset, Function = 0, Calls = 0;
    };
    std::optional<EmptyDeviceWalk> Walk;
    uint32_t Features = 0;
    std::optional<uint64_t> Transport;
    std::variant<std::monostate, Workqueue, SlabCache, EmptyHashTable, PerNet,
                 NetDevice, Directory, IORegion, IRQController, IRQAction,
                 TraceInstance, BlockDevice, PlatformDevice, PlatformGroup,
                 CharacterDevice, DeviceClass, ClassDevice, HotplugState,
                 TTYAllocation, TTYRegistration, USBGroup, USBHeap, USBChild>
        Resource;
    bool namedResource() const {
      return !std::holds_alternative<std::monostate>(Resource);
    }
    std::optional<uint64_t> handle() const {
      if (const auto *A = std::get_if<IORegion>(&Resource))
        return A->Handle;
      if (const auto *T = std::get_if<TraceInstance>(&Resource))
        return T->Handle;

      if (const auto *I = std::get_if<IRQController>(&Resource))
        return I->Handle;
      if (const auto *D = std::get_if<Directory>(&Resource))
        return D->Handle;
      if (const auto *Q = std::get_if<Workqueue>(&Resource))
        return Q->Handle;
      if (const auto *C = std::get_if<SlabCache>(&Resource))
        return C->Handle;
      if (const auto *P = std::get_if<PlatformDevice>(&Resource))
        return P->Handle;
      if (const auto *D = std::get_if<ClassDevice>(&Resource))
        return D->Handle;
      if (Trigger)
        return Trigger->Handle;
      return Transport;
    }
    bool usesHandle(uint64_t Value) const {
      if (auto *D = std::get_if<NetDevice>(&Resource))
        return D->HeaderOps == Value;

      if (auto *T = std::get_if<EmptyHashTable>(&Resource))
        return T->Hash == Value || T->Worker == Value;
      return handle() == Value ||
             (Serial && (Serial->State == Value || Serial->TTY == Value));
    }
    bool failed() const { return Error || handle() == 0; }
    bool active() const { return !failed() && !Released; }
    bool overlaps(uint64_t Start, uint64_t Length) const;
    void reportResource(llvm::json::Object &O) const;
    bool usbResource() const {
      return std::holds_alternative<USBGroup>(Resource) ||
             std::holds_alternative<USBHeap>(Resource) ||
             std::holds_alternative<USBChild>(Resource);
    }
    void reportUSB(llvm::json::Object &O) const;
    void reportTTY(llvm::json::Object &O) const;
    void reportCharacter(llvm::json::Object &O) const;
    void reportPlatform(llvm::json::Object &O) const;
  };
  llvm::Expected<bool> readBinaryAttribute(KernelServices &Services,
                                           ExecutionBackend &CPU,
                                           const IntegerABI &ABI,
                                           llvm::ArrayRef<uint64_t> Args);
  llvm::Error decodeUSB(const llvm::json::Object &O);
  llvm::Expected<bool> handleUSB(KernelServices &Services,
                                 ExecutionBackend &CPU, const IntegerABI &ABI,
                                 llvm::StringRef Name,
                                 llvm::ArrayRef<uint64_t> Args);
  llvm::Error decodeTTY(const llvm::json::Object &O);
  llvm::Expected<bool> handleTTY(KernelServices &Services,
                                 ExecutionBackend &CPU, const IntegerABI &ABI,
                                 llvm::StringRef Name,
                                 llvm::ArrayRef<uint64_t> Args);
  static bool platformHelper(llvm::StringRef Name);
  llvm::Error bindPlatformViews(const std::optional<KernelDriverPolicy> &Policy,
                                unsigned WordSize);
  llvm::Error decodePlatform(const llvm::json::Object &O);
  llvm::Error decodePlatformGroup(const llvm::json::Object &O);
  llvm::Error checkPlatformGroup(KernelServices &Services,
                                 ExecutionBackend &CPU, const Record &R,
                                 llvm::ArrayRef<uint64_t> Args,
                                 bool Unregister) const;
  llvm::Expected<bool> handlePlatform(KernelServices &Services,
                                      ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name,
                                      llvm::ArrayRef<uint64_t> Args);
  llvm::Error decodeCharacter(const llvm::json::Object &O);
  bool characterRangeAvailable(uint32_t Major, uint32_t Minor, uint32_t Count,
                               bool Dynamic) const;
  llvm::Expected<bool> handleCharacter(KernelServices &Services,
                                       ExecutionBackend &CPU,
                                       const IntegerABI &ABI,
                                       llvm::StringRef Name,
                                       llvm::ArrayRef<uint64_t> Args);
  bool hasActiveDevice(const Record &Class) const;
  llvm::Expected<bool> handleClassDevice(KernelServices &Services,
                                         ExecutionBackend &CPU,
                                         const IntegerABI &ABI,
                                         llvm::StringRef Name,
                                         llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<bool> handleClass(KernelServices &Services,
                                   ExecutionBackend &CPU, const IntegerABI &ABI,
                                   llvm::StringRef Name,
                                   llvm::ArrayRef<uint64_t> Args);
  static bool ioRegionHelper(llvm::StringRef Name) {
    return Name == "__request_region" || Name == "__release_region";
  }
  llvm::Error decodeIORegion(const llvm::json::Object &O);
  llvm::Error bindIORegions(const KernelLayout &Layout, bool I386,
                            unsigned MappingBits);
  llvm::Expected<bool> handleIORegion(KernelServices &Services,
                                      ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name,
                                      llvm::ArrayRef<uint64_t> Args);
  static bool directoryHelper(llvm::StringRef Name);
  llvm::Error decodeDirectory(const llvm::json::Object &O);
  llvm::Expected<bool> handleDirectory(KernelServices &Services,
                                       ExecutionBackend &CPU,
                                       const IntegerABI &ABI,
                                       llvm::StringRef Name,
                                       llvm::ArrayRef<uint64_t> Args);
  void removeProcTree(Record &Root);
  void dropObject(Record &Object, bool Detach);
  llvm::Error decodeHashTable(const llvm::json::Object &O);
  llvm::Expected<bool> handleHashTable(KernelServices &Services,
                                       ExecutionBackend &CPU,
                                       const IntegerABI &ABI,
                                       llvm::StringRef Name,
                                       llvm::ArrayRef<uint64_t> Args);

  llvm::Expected<bool> handleCache(KernelServices &Services,
                                   ExecutionBackend &CPU, const IntegerABI &ABI,
                                   llvm::StringRef Name,
                                   llvm::ArrayRef<uint64_t> Args);
  llvm::Error registrationError(llvm::StringRef Name,
                                const llvm::Twine &Detail) const;
  llvm::Expected<std::string> queueName(KernelServices &Services,
                                        ExecutionBackend &CPU,
                                        const IntegerABI &ABI,
                                        llvm::StringRef Name,
                                        const Workqueue &Queue) const;
  static bool traceHelper(llvm::StringRef Name);
  llvm::Error decodeTrace(const llvm::json::Object &O);
  llvm::Expected<bool> handleTrace(KernelServices &Services,
                                   ExecutionBackend &CPU, const IntegerABI &ABI,
                                   llvm::StringRef Name,
                                   llvm::ArrayRef<uint64_t> Args);

  static bool irqActionHelper(llvm::StringRef Name);
  static bool ttyHelper(llvm::StringRef Name);
  static bool usbHelper(llvm::StringRef Name);
  llvm::Error decodeIRQAction(const llvm::json::Object &O);
  llvm::Expected<bool> handleIRQAction(KernelServices &Services,
                                       ExecutionBackend &CPU,
                                       const IntegerABI &ABI,
                                       llvm::StringRef Name,
                                       llvm::ArrayRef<uint64_t> Args);

  static bool irqDomainHelper(llvm::StringRef Name);
  llvm::Error decodeIRQ(const llvm::json::Object &O);
  llvm::Expected<bool> handleIRQ(KernelServices &Services,
                                 ExecutionBackend &CPU, const IntegerABI &ABI,
                                 llvm::StringRef Name,
                                 llvm::ArrayRef<uint64_t> Args);

  llvm::Error decodeResource(const llvm::json::Object &O);
  llvm::Error checkHandle(uint64_t Handle, llvm::StringRef Kind) const;
  static llvm::Error checkUnmapped(ExecutionBackend &CPU, uint64_t Handle,
                                   llvm::StringRef Kind);
  llvm::Error decodeNetDevice(const llvm::json::Object &O);
  llvm::Expected<bool> netDeviceCall(KernelServices &S, ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name,
                                     llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<bool> setupNetDevice(KernelServices &S, ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name,
                                      llvm::ArrayRef<uint64_t> Args);
  llvm::Error finishNetDevice(KernelServices &S, ExecutionBackend &CPU,
                              const IntegerABI &ABI, const DriverCall &Call);

  llvm::Error decodePerNet(const llvm::json::Object &O);
  llvm::Expected<bool> handlePerNet(KernelServices &Services,
                                    ExecutionBackend &CPU,
                                    const IntegerABI &ABI, llvm::StringRef Name,
                                    uint64_t Address);
  llvm::Error finishPerNet(KernelServices &Services, ExecutionBackend &CPU,
                           const IntegerABI &ABI, const DriverCall &Call);
  llvm::Error checkPerNet(KernelServices &Services, ExecutionBackend &CPU,
                          const Record &R, bool Unlinked) const;

  llvm::Error decodeHotplug(const llvm::json::Object &O);
  llvm::Expected<bool> handleHotplug(KernelServices &Services,
                                     ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name,
                                     llvm::ArrayRef<uint64_t> Args);
  llvm::Expected<bool> handleResource(KernelServices &Services,
                                      ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name,
                                      llvm::ArrayRef<uint64_t> Args);
  llvm::Error finishIDSetup(KernelServices &Services, ExecutionBackend &CPU,
                            const IntegerABI &ABI);
  llvm::Error finishHotplug(ExecutionBackend &CPU, const IntegerABI &ABI,
                            const DriverCall &Call);
  std::optional<DriverCall> PendingCall;
  uint64_t ViewBytes = 0;
  std::vector<Record> Records;
  uint64_t Owner = 0, PortRoot = 0;
  unsigned RegionBits = 0;
  size_t Next = 0;
  unsigned Releases = 0;
};

/// Single-caller work items held pending until the guest cancels them.
/// There is no worker thread. An unbalanced queue remains observable.
class KernelDeferredWork {
public:
  bool empty() const { return Items.empty(); }
  static bool handles(llvm::StringRef Name);
  static constexpr uint64_t ContainerBase = 0x30400000;
  uint64_t reservedBytes() const { return ContainerBytes; }
  llvm::Expected<std::vector<uint8_t>> containers(unsigned Word) const;
  bool pendingOn(uint64_t Queue) const;
  llvm::Expected<uint64_t> bindTimer(llvm::StringRef Work,
                                     llvm::StringRef Dependency, unsigned Word,
                                     unsigned TimerSize,
                                     uint64_t InitialFunction,
                                     uint32_t InitialFlags);
  bool overlaps(uint64_t Address, uint64_t Size) const;
  static llvm::Expected<KernelDeferredWork>
  decode(const llvm::json::Value &Input);
  llvm::Error bind(const KernelDriverModules &Modules,
                   const KernelDrivers &Drivers);
  llvm::json::Object report() const;
  llvm::Expected<uint64_t> call(KernelServices &Services, ExecutionBackend &CPU,
                                const IntegerABI &ABI, llvm::StringRef Name,
                                llvm::ArrayRef<uint64_t> Args);

private:
  // A caller-provided device may own a work item without an ELF symbol.
  // Keep these objects outside the module, heap and import address ranges.
  struct Container {
    uint64_t Size, Offset, PoolShift;
    uint64_t TimerFunction = 0;
    uint32_t TimerFlags = 0;
  };
  uint64_t ContainerBytes = 0;
  struct Item {
    std::string Symbol, Function, Dependency;
    std::optional<Container> Owner;
    bool CPERRegistered = false;
    uint64_t CPERRegistrations = 0, CPERUnregistrations = 0;
    uint64_t Queue = 0, Address = 0, Size = 0, Callback = 0;
    uint32_t CPU = 0;
    uint64_t Enqueued = 0, Cancelled = 0, Duplicates = 0, IdleCancels = 0;
    uint64_t Timer = 0, Modifications = 0;
    std::optional<uint64_t> PendingData;
  };
  std::vector<Item> Items;
};
} // namespace neverd::emulation::linux_supervisor
#endif
