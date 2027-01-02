//===- LinuxKernelDrivers.cpp - Standalone module registration ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay the registration boundary of module_driver() wrappers. The checked
/// CPU still executes the module's init, error paths, unwind and exit code.
/// No device is enumerated and no host or guest probe callback is run.

#include "LinuxKernelDrivers.h"

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelImports.h"
#include "LinuxKernelReader.h"
#include "LinuxKernelThread.h"

#include "neverd/emulation/CPU.h"
#include "neverd/emulation/ExecutionLimits.h"
#include "neverd/emulation/Limits.h"
#include "neverd/loader/LinuxModuleImports.h"
#include "neverd/modules/ModuleImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

// include/acpi/video.h, enum acpi_backlight_type. A final selection
// never returns the internal 'undef' value.
constexpr llvm::StringRef Backlights[] = {
    "none",          "video",      "vendor",   "native",
    "nvidia-wmi-ec", "apple-gmux", "dell-uart"};

// H2G, G2H, DGRAM and LOCAL are exclusive roles, even if a single
// vsock_transport provides more than one of them.
constexpr uint32_t TransportRoles = 0xF;

// Some bus macros pass THIS_MODULE first. HDA passes the module name
// before the owner, unlike e.g. PCI. Match the exact imported entry point.
enum ArgumentOrder {
  DriverOwner,
  OwnerDriver,
  DriverOwnerName,
  DriverNameOwner,
  DriverEmbeddedOwner,
  ObjectOnly
};
struct RegistrationAPI {
  llvm::StringLiteral Kind, Register, Unregister;
  ArgumentOrder Order = DriverOwner;
  llvm::StringRef Legacy = {};
  llvm::StringRef Selector = {};
  // PnP takes one driver object. Other buses can have an older one-argument
  // export and a newer export with an explicit module owner.
  llvm::StringRef embeddedOwnerImport() const {
    return Order == DriverEmbeddedOwner ? llvm::StringRef(Register) : Legacy;
  }
  bool matches(llvm::StringRef Name) const {
    return Name == Register || Name == Unregister ||
           (!Legacy.empty() && Name == Legacy);
  }
  // These registration and removal pairs both take (parent, object).
  bool hasParent() const {
    return Kind == "bus_notifier" || Kind == "sysfs_bin" ||
           Kind == "driver_file";
  }
  bool standaloneNotifier() const {
    return Kind == "netdevice_notifier" || Kind == "inetaddr_notifier" ||
           Kind == "inet6addr_notifier" || Kind == "pm_notifier" ||
           Kind == "cpu_pm_notifier" || Kind == "netlink_notifier";
  }
  bool simpleObject() const {
    return Kind == "class" || Kind == "bus_type" || Kind == "misc" ||
           Kind == "led_trigger";
  }
  bool supportsI386() const {
    // Direct bus APIs take only pointers, including any embedded owner.
    // Object-only APIs require a separate check of their guest layouts.
    return Order != ObjectOnly || simpleObject() || Kind == "device_driver" ||
           Kind == "bus_notifier" || Kind == "acpi_bus_type" ||
           Kind == "textsearch" || Kind == "driver_file" ||
           Kind == "genl_family" || Kind == "uart_driver" ||
           Kind == "led_trigger_simple" || Kind == "target_fabric" ||
           createsTransport() || standaloneNotifier();
  }
  bool hasModuleName() const {
    return Order == DriverOwnerName || Order == DriverNameOwner;
  }
  bool returnsVoid() const {
    return Kind == "p9_transport" || Kind == "packet_type" ||
           Kind == "led_trigger_simple";
  }
  bool createsTransport() const {
    return Kind == "sas" || Kind == "sas_domain" || Kind == "fc_transport" ||
           Kind == "spi_transport" || Kind == "iscsi_transport";
  }
  llvm::Error checkFields(const j::Object &O) const {
    if (Order != ObjectOnly)
      return keys(O,
                  {"bus", "driver", "module_name", "driver_offset",
                   "owner_offset", "owner_is_null", "errno",
                   "unregister_after_error", "device_walk", "dependency_id"});
    if (simpleObject())
      return keys(O, {Kind, "errno", "dependency_id"});
    if (Kind == "device_driver")
      return keys(O, {Kind, "name", "bus_symbol", "driver_offset", "errno",
                      "dependency_id"});

    if (createsTransport())
      return keys(O, {Kind, "transport"});
    if (Kind == "target_fabric")
      return keys(O, {Kind, "name", "alias", "errno"});
    if (Kind == "led_trigger_simple")
      return keys(O, {Kind, "name", "trigger"});
    if (Kind == "uart_driver")
      return keys(O, {Kind, "driver_name", "dev_name", "major", "minor", "nr",
                      "state", "tty_driver", "errno"});
    if (Kind == "genl_family")
      return keys(O, {Kind, "name", "version", "module_offset", "id", "groups",
                      "group_size", "mcgrp_offset", "errno", "dependency_id"});
    if (Kind == "vsock")
      return keys(O, {Kind, "features", "errno"});
    if (Kind == "bus_notifier")
      return keys(O, {Kind, "bus_symbol", "callback", "errno"});
    if (standaloneNotifier())
      return keys(O, {Kind, "callback", "errno", "dependency_id"});
    if (Kind == "textsearch")
      return keys(O, {Kind, Selector, "init", "find", "destroy", "get_pattern",
                      "get_pattern_len", "errno"});
    if (Kind == "can_proto")
      return keys(
          O, {Kind, Selector, "socket_type", "ops", "prot", "name", "errno"});
    if (Kind == "proto")
      return keys(O, {Kind, Selector, "alloc_slab", "errno"});
    if (Kind == "packet_type")
      return keys(O, {Kind, Selector, "receive"});
    if (Kind == "lowpan_nhc")
      return keys(O, {Kind, Selector, "id_setup", "errno"});
    if (Kind == "sock_family")
      return keys(O, {Kind, Selector, "create", "errno"});
    if (Kind == "p9_transport")
      return keys(O, {Kind, Selector, "create"});
    if (Kind == "driver_file")
      return keys(O, {Kind, "pci_driver", "device_driver_offset", "name",
                      "mode", "show", "store", "errno"});
    if (Kind == "sysfs_bin")
      return keys(O, {Kind, "parent_symbol", "name", "read", "errno"});
    if (!Selector.empty())
      return keys(O, {Kind, Selector, "errno"});
    return keys(O, {Kind, "errno"});
  }
};
constexpr RegistrationAPI Registrations[] = {
    {"uart_driver", "uart_register_driver", "uart_unregister_driver",
     ObjectOnly},
    {"class", "class_register", "class_unregister", ObjectOnly},
    {"misc", "misc_register", "misc_deregister", ObjectOnly},
    {"bus_type", "bus_register", "bus_unregister", ObjectOnly},
    {"device_driver", "driver_register", "driver_unregister", ObjectOnly},
    {"rate_control", "ieee80211_rate_control_register",
     "ieee80211_rate_control_unregister", ObjectOnly},
    {"rtnl_link", "rtnl_link_register", "rtnl_link_unregister", ObjectOnly},
    {"genl_family", "genl_register_family", "genl_unregister_family",
     ObjectOnly},
    {"pm_notifier", "register_pm_notifier", "unregister_pm_notifier",
     ObjectOnly},
    {"netlink_notifier", "netlink_register_notifier",
     "netlink_unregister_notifier", ObjectOnly},
    {"cpu_pm_notifier", "cpu_pm_register_notifier",
     "cpu_pm_unregister_notifier", ObjectOnly},
    {"netdevice_notifier", "register_netdevice_notifier",
     "unregister_netdevice_notifier", ObjectOnly},
    {"inetaddr_notifier", "register_inetaddr_notifier",
     "unregister_inetaddr_notifier", ObjectOnly},
    {"inet6addr_notifier", "register_inet6addr_notifier",
     "unregister_inet6addr_notifier", ObjectOnly},
    {"can_proto",
     "can_proto_register",
     "can_proto_unregister",
     ObjectOnly,
     {},
     "protocol"},
    {"textsearch",
     "textsearch_register",
     "textsearch_unregister",
     ObjectOnly,
     {},
     "name"},
    {"proto", "proto_register", "proto_unregister", ObjectOnly, {}, "name"},
    {"packet_type",
     "dev_add_pack",
     "dev_remove_pack",
     ObjectOnly,
     {},
     "ethertype"},
    {"lowpan_nhc",
     "lowpan_nhc_add",
     "lowpan_nhc_del",
     ObjectOnly,
     {},
     "next_header"},
    {"ppp_compressor",
     "ppp_register_compressor",
     "ppp_unregister_compressor",
     ObjectOnly,
     {},
     "protocol"},
    {"sock_family",
     "sock_register",
     "sock_unregister",
     ObjectOnly,
     {},
     "family"},
    {"p9_transport",
     "v9fs_register_trans",
     "v9fs_unregister_trans",
     ObjectOnly,
     {},
     "name"},
    {"sysfs_bin", "sysfs_create_bin_file", "sysfs_remove_bin_file", ObjectOnly},
    {"driver_file", "driver_create_file", "driver_remove_file", ObjectOnly},
    {"sock_diag",
     "sock_diag_register",
     "sock_diag_unregister",
     ObjectOnly,
     {},
     "family"},
    {"tty_ldisc",
     "tty_register_ldisc",
     "tty_unregister_ldisc",
     ObjectOnly,
     {},
     "number"},
    {"acpi_bus_type", "register_acpi_bus_type", "unregister_acpi_bus_type",
     ObjectOnly},
    {"bus_notifier", "bus_register_notifier", "bus_unregister_notifier",
     ObjectOnly},
    {"filesystem", "register_filesystem", "unregister_filesystem", ObjectOnly},
    {"vsock", "vsock_core_register", "vsock_core_unregister", ObjectOnly},
    {"sas", "sas_attach_transport", "sas_release_transport", ObjectOnly},
    {"sas_domain", "sas_domain_attach_transport", "sas_release_transport",
     ObjectOnly},
    {"fc_transport", "fc_attach_transport", "fc_release_transport", ObjectOnly},
    {"target_fabric", "target_register_template", "target_unregister_template",
     ObjectOnly},
    {"spi_transport", "spi_attach_transport", "spi_release_transport",
     ObjectOnly},
    {"iscsi_transport", "iscsi_register_transport",
     "iscsi_unregister_transport", ObjectOnly},
    {"led_trigger", "led_trigger_register", "led_trigger_unregister",
     ObjectOnly},
    {"led_trigger_simple", "led_trigger_register_simple",
     "led_trigger_unregister_simple", ObjectOnly},
    {"platform", "__platform_driver_register", "platform_driver_unregister"},
    {"i2c", "i2c_register_driver", "i2c_del_driver", OwnerDriver},
    {"pci", "__pci_register_driver", "pci_unregister_driver", DriverOwnerName},
    {"usb", "usb_register_driver", "usb_deregister", DriverOwnerName},
    {"usb_device", "usb_register_device_driver",
     "usb_deregister_device_driver"},
    {"spi", "__spi_register_driver", "driver_unregister", OwnerDriver},
    {"hid", "__hid_register_driver", "hid_unregister_driver", DriverOwnerName},
    {"serio", "__serio_register_driver", "serio_unregister_driver",
     DriverOwnerName},
    {"auxiliary", "__auxiliary_driver_register", "auxiliary_driver_unregister",
     DriverOwnerName},
    {"vmbus", "__vmbus_driver_register", "vmbus_driver_unregister",
     DriverOwnerName},
    {"hda", "__hda_codec_driver_register", "hda_codec_driver_unregister",
     DriverNameOwner},
    {"mipi_dsi", "mipi_dsi_driver_register_full", "mipi_dsi_driver_unregister"},
    {"wmi", "__wmi_driver_register", "wmi_driver_unregister"},
    {"soundwire", "__sdw_register_driver", "sdw_unregister_driver"},
    {"serdev", "__serdev_device_driver_register", "driver_unregister"},
    {"dp_aux", "__dp_aux_dp_driver_register", "dp_aux_dp_driver_unregister"},
    {"pnp", "pnp_register_driver", "pnp_unregister_driver",
     DriverEmbeddedOwner},
    {"amba", "__amba_driver_register", "amba_driver_unregister", DriverOwner,
     "amba_driver_register"},
    {"virtio", "__register_virtio_driver", "unregister_virtio_driver",
     DriverOwner, "register_virtio_driver"},
    {"sdio", "__sdio_register_driver", "sdio_unregister_driver", DriverOwner,
     "sdio_register_driver"},
    {"acpi", "__acpi_bus_register_driver", "acpi_bus_unregister_driver",
     DriverOwner, "acpi_bus_register_driver"}};

auto registrationAPI(llvm::StringRef Kind) {
  return llvm::find_if(Registrations,
                       [&](const auto &A) { return A.Kind == Kind; });
}

struct Object {
  uint64_t Address, Size;
};

bool objectsOverlap(Object A, Object B) {
  return A.Address < B.Address + B.Size && B.Address < A.Address + A.Size;
}

bool knownSocketProtocolSize(uint64_t Size) {
  return Size == 416 || Size == 432 || Size == 448 || Size == 456 ||
         Size == 464;
}

llvm::Expected<Object> resolve(const modules::ModuleImage &Image,
                               const KernelLayout &Layout, llvm::StringRef Name,
                               uint64_t WordSize = 8) {
  auto S = Image.lookupSymbol(Name);
  if (!S)
    return S.takeError();
  if (!*S || (**S).Kind != modules::SymbolKind::Data || (**S).Size < WordSize)
    return failure("missing driver data object: " + Name);
  auto Address = Layout.resolveSymbol(Name, *S);
  if (!Address)
    return Address.takeError();
  if (!*Address || !(**Address) || **Address % WordSize ||
      **Address > UINT64_MAX - (**S).Size || Layout.executable(**Address))
    return failure("invalid driver data object: " + Name);
  return Object{**Address, (**S).Size};
}

llvm::Expected<uint64_t> resolveFunction(const modules::ModuleImage &Image,
                                         const KernelLayout &Layout,
                                         llvm::StringRef Name,
                                         llvm::StringRef Role) {
  auto F = Image.lookupSymbol(Name);
  if (!F)
    return F.takeError();
  if (!*F || (**F).Kind != modules::SymbolKind::Function)
    return failure("missing " + Role + " function: " + Name);
  auto A = Layout.resolveSymbol(Name, *F);
  if (!A)
    return A.takeError();
  if (!*A || !**A || !Layout.executable(**A))
    return failure("invalid " + Role + " function: " + Name);
  return **A;
}
} // namespace

// Use the driver's own symbols for THIS_MODULE and the continuation. A
// callback imported from another image cannot be dispatched as local code.
llvm::Error KernelFirmware::bind(const modules::ModuleImage &Image,
                                 const KernelLayout &Layout, unsigned Width) {
  if (!AsyncRequests)
    return llvm::Error::success();
  auto Owner = resolve(Image, Layout, "__this_module", Width);
  if (!Owner)
    return Owner.takeError();
  Module = Owner->Address;
  for (auto &R : Requests) {
    if (!R.Work)
      continue;
    auto Entry =
        resolveFunction(Image, Layout, R.Work->Callback, "firmware callback");
    if (!Entry)
      return Entry.takeError();
    R.Work->Entry = *Entry;
    if (!R.Work->CompletionSymbol.empty()) {
      auto C = resolve(Image, Layout, R.Work->CompletionSymbol, Width);
      if (!C)
        return C.takeError();
      if (C->Size < 4 * Width)
        return failure("firmware completion object is too small");
      R.Work->Completion = C->Address;
    }
  }
  return llvm::Error::success();
}

llvm::Expected<KernelDriverPolicy>
KernelDriverPolicy::decode(const j::Value &Input) {
  const auto *O = Input.getAsObject();
  if (!O || O->empty())
    return failure("driver_policy requires a nonempty object");
  if (auto E = keys(*O, {"usb_disabled",
                         "firmware_drivers_only",
                         "probe_enomem_log",
                         "probe_deferred_debug",
                         "hyperv_initialized",
                         "drm_debug",
                         "debugfs",
                         "debugfs_bool_ulong_dentry",
                         "need_resched",
                         "softirqs",
                         "pointer_ids",
                         "completion_timeouts",
                         "sysfs_links",
                         "missing_symbols",
                         "lockdown",
                         "taint",
                         "pci_devices",
                         "network_devices",
                         "acpi_devices",
                         "acpi_tables",
                         "acpi_resources_enforced",
                         "acpi_resource_checks",
                         "acpi_backlight",
                         "idle_workqueues",
                         "cxl_bus_wq",
                         "cxl_einj",
                         "idle_timers",
                         "rcu_callbacks",
                         "mmu_notifier_callbacks",
                         "vga_switcheroo",
                         "wmi_guids"}))
    return std::move(E);
  KernelDriverPolicy P;
  auto Empty = [&](llvm::StringRef Field, bool &Flag) -> llvm::Error {
    if (O->get(Field)) {
      if (O->getString(Field) != "none")
        return failure("driver_policy." + Field + " only supports none");
      Flag = true;
    }
    return llvm::Error::success();
  };
  if (auto E = Empty("pci_devices", P.NoPCIDevices))
    return std::move(E);
  if (auto E = Empty("acpi_devices", P.NoACPIDevices))
    return std::move(E);
  if (auto E = Empty("acpi_tables", P.NoACPITables))
    return std::move(E);
  if (auto E = Empty("network_devices", P.NoNetworkDevices))
    return std::move(E);
  if (auto E = Empty("rcu_callbacks", P.NoRCUCallbacks))
    return std::move(E);
  if (auto E = Empty("mmu_notifier_callbacks", P.NoMMUNotifierCallbacks))
    return std::move(E);
  if (auto E = Empty("vga_switcheroo", P.NoVGASwitcheroo))
    return std::move(E);
  if (O->get("wmi_guids")) {
    const auto *List = O->getArray("wmi_guids");
    if (!List || List->size() > 256)
      return failure("wmi_guids requires an array of up to 256 GUIDs");
    auto &Guids = P.WMIGuids.emplace();
    for (const auto &V : *List) {
      auto ID = V.getAsString();
      if (!ID || ID->size() != 36)
        return failure("wmi_guids requires 36-character GUIDs");
      for (unsigned I = 0; I < 36; ++I) {
        const bool Dash = I == 8 || I == 13 || I == 18 || I == 23;
        if (Dash ? (*ID)[I] != '-' : !llvm::isHexDigit((*ID)[I]))
          return failure("invalid GUID in wmi_guids");
      }
      if (!Guids.insert(ID->lower()).second)
        return failure("duplicate GUID in wmi_guids");
    }
  }
  if (O->get("pointer_ids")) {
    if (O->getString("pointer_ids") != "pending")
      return failure("driver_policy.pointer_ids expects pending");
    P.PointerIDsPending = true;
  }
  if (O->get("completion_timeouts")) {
    if (O->getString("completion_timeouts") != "expire")
      return failure("driver_policy.completion_timeouts expects expire");
    P.ExpireCompletionTimeouts = true;
  }
  if (O->get("taint")) {
    const auto *T = O->getObject("taint");
    if (!T)
      return failure("expected a driver_policy.taint object");
    if (auto E = keys(*T, {"initial", "panic_on_taint"}))
      return std::move(E);
    auto Initial = number(T->get("initial"), "initial taint mask");
    if (!Initial)
      return Initial.takeError();
    auto Panic = number(T->get("panic_on_taint"), "panic_on_taint");
    if (!Panic)
      return Panic.takeError();
    if ((*Initial | *Panic) >> TaintPolicy::Count)
      return failure("unsupported taint mask");
    P.Taint =
        TaintPolicy{uint32_t(*Initial), uint32_t(*Panic), uint32_t(*Initial)};
  }

  if (O->get("lockdown")) {
    auto *L = O->getObject("lockdown");
    if (!L || L->empty())
      return failure("lockdown requires an observed check");
    for (auto &[Name, Value] : *L) {
      auto Status = Value.getAsInteger();
      if (!Status || *Status > 0 || *Status < -4095)
        return failure("lockdown expects zero or a negative errno");
      if (Name == "dev_mem")
        P.DeviceMemory.Status = int(*Status);
      else if (Name == "module_parameters")
        P.ModuleParameters.Status = int(*Status);
      else
        return failure("unsupported lockdown reason");
    }
  }

  if (O->get("missing_symbols")) {
    const auto *List = O->getArray("missing_symbols");
    if (!List || List->empty() || List->size() > 64)
      return failure("missing_symbols requires 1 to 64 names");
    for (const auto &V : *List) {
      auto S = V.getAsString();
      if (!S || S->empty() || S->size() > 255 || S->contains('\0') ||
          !P.MissingSymbols.try_emplace(S->str(), 0).second)
        return failure("missing_symbols requires distinct symbol names");
    }
  }

  if (O->get("sysfs_links")) {
    const auto *List = O->getArray("sysfs_links");
    if (!List || List->empty() || List->size() > 64)
      return failure("sysfs_links requires 1 to 64 named links");
    for (const auto &V : *List) {
      const auto *Link = V.getAsObject();
      if (!Link)
        return failure("expected a sysfs_links object");
      if (auto E = keys(*Link, {"parent", "name", "present"}))
        return std::move(E);
      auto Parent = text(*Link, "parent", 512);
      if (!Parent)
        return Parent.takeError();
      auto Name = text(*Link, "name", 255);
      if (!Name)
        return Name.takeError();
      auto Present = Link->getBoolean("present");
      if (!Present || *Name == "." || *Name == ".." ||
          Name->find('/') != std::string::npos)
        return failure("sysfs_links requires a basename and boolean present");
      if (llvm::any_of(P.SysfsLinks, [&](const auto &Other) {
            return Other.Parent == *Parent && Other.Name == *Name;
          }))
        return failure("duplicate sysfs link");
      P.SysfsLinks.push_back({std::move(*Parent), std::move(*Name), *Present});
    }
  }
  if (O->get("idle_timers")) {
    const auto *List = O->getArray("idle_timers");
    if (!List || List->empty() || List->size() > 64)
      return failure("idle_timers requires 1 to 64 module objects");
    for (const auto &V : *List) {
      const auto *Item = V.getAsObject();
      if (!Item)
        return failure("expected an idle timer object");
      if (auto E = keys(*Item, {"symbol", "offset", "size"}))
        return std::move(E);
      auto Symbol = text(*Item, "symbol", 512);
      if (!Symbol)
        return Symbol.takeError();
      auto Offset = number(Item->get("offset"), "offset", 0);
      if (!Offset)
        return Offset.takeError();
      auto Size = number(Item->get("size"), "size");
      if (!Size)
        return Size.takeError();
      P.IdleTimers.push_back({std::move(*Symbol), *Offset, *Size});
    }
  }
  if (O->get("idle_workqueues")) {
    auto *Queues = O->getArray("idle_workqueues");
    if (!Queues || Queues->empty() ||
        Queues->size() > limits::emulation::kLinuxKernelMaxImports)
      return failure("idle_workqueues requires a bounded nonempty array");
    for (const auto &V : *Queues) {
      auto Queue = number(&V, "idle_workqueues");
      if (!Queue)
        return Queue.takeError();
      if (!*Queue || !P.IdleQueues.insert(*Queue).second)
        return failure("idle_workqueues requires distinct non-null handles");
    }
  }
  if (O->get("cxl_einj")) {
    if (O->getString("cxl_einj") != "off")
      return failure("driver_policy.cxl_einj only supports off");
    P.CXLEinjOff = true;
  }

  if (const auto *V = O->get("cxl_bus_wq")) {
    auto Handle = number(V, "cxl_bus_wq");
    if (!Handle)
      return Handle.takeError();
    if (!P.IdleQueues.contains(*Handle))
      return failure("cxl_bus_wq must name a declared idle_workqueues handle");
    P.CXLBusQueue = *Handle;
  }
  if (const auto *V = O->get("acpi_backlight")) {
    const auto *B = V->getAsObject();
    if (!B || !B->getString("type"))
      return failure("acpi_backlight requires a type");
    if (auto E = keys(*B, {"type", "auto_detect"}))
      return std::move(E);
    auto It = llvm::find(Backlights, *B->getString("type"));
    if (It == std::end(Backlights))
      return failure("invalid acpi_backlight.type");
    auto Auto = B->getBoolean("auto_detect");
    if (B->get("auto_detect") && !Auto)
      return failure("acpi_backlight.auto_detect requires a boolean");
    P.ACPIBacklight =
        BacklightSelection{unsigned(It - std::begin(Backlights)), Auto};
  }
  if (O->get("need_resched")) {
    if (O->getBoolean("need_resched") != false)
      return failure("driver_policy.need_resched only supports false");
    P.NoReschedule = true;
  }
  if (const auto *V = O->get("softirqs")) {
    const auto *Q = V->getAsObject();
    if (!Q || !P.NoReschedule || Q->getInteger("pending") != 0)
      return failure("softirqs requires pending=0 and need_resched=false");
    if (auto E = keys(*Q, {"pending", "preempt_count_offset", "per_cpu_offset",
                           "lock_offset"}))
      return std::move(E);
    auto &B = P.BottomHalves.emplace(SoftIRQ{});
    if (const auto *V = Q->get("lock_offset")) {
      auto N = number(V, "lock_offset");
      if (!N)
        return N.takeError();
      if (*N != 0x200 && *N != 0x201)
        return failure("expected SOFTIRQ_LOCK_OFFSET of 0x200 or 0x201");
      B.LockOffset = unsigned(*N);
    }
    if (const auto *V = Q->get("per_cpu_offset")) {
      auto N = number(V, "per_cpu_offset");
      if (!N)
        return N.takeError();
      if (*N % 4 || Q->get("preempt_count_offset"))
        return failure("expected an aligned x86 softirqs.per_cpu_offset");
      B.PerCPUOffset = *N;
    }
    if (Q->get("preempt_count_offset")) {
      auto Offset =
          number(Q->get("preempt_count_offset"), "preempt_count_offset");
      if (!Offset)
        return Offset.takeError();
      if (*Offset != 8 && *Offset != 16)
        return failure("unsupported arm64 preempt_count_offset");
      B.Offset = *Offset;
    }
  }

  auto ReadFlag = [&](llvm::StringRef Key,
                      std::optional<bool> &Flag) -> llvm::Error {
    if (O->get(Key)) {
      Flag = O->getBoolean(Key);
      if (!Flag)
        return failure(Key + " requires a boolean");
    }
    return llvm::Error::success();
  };
  if (auto E = ReadFlag("acpi_resources_enforced", P.ACPIResourcesEnforced))
    return std::move(E);
  if (O->get("acpi_resource_checks")) {
    if (O->getString("acpi_resource_checks") != "off" ||
        P.ACPIResourcesEnforced.value_or(false))
      return failure("acpi_resource_checks requires off without enforcement");
    P.ACPIResourceChecksOff = true;
  }
  if (auto E = ReadFlag("usb_disabled", P.USBDisabled))
    return std::move(E);
  if (auto E = ReadFlag("firmware_drivers_only", P.FirmwareDriversOnly))
    return std::move(E);
  if (auto E = ReadFlag("probe_enomem_log", P.ProbeENOMEMLog))
    return std::move(E);
  if (auto E = ReadFlag("probe_deferred_debug", P.ProbeDeferredDebug))
    return std::move(E);
  if (auto E = ReadFlag("hyperv_initialized", P.HyperVInitialized))
    return std::move(E);
  if (O->get("debugfs")) {
    if (O->getString("debugfs") != "off")
      return failure("driver_policy.debugfs only supports off");
    P.DebugFSOff = true;
  }
  if (auto E = ReadFlag("debugfs_bool_ulong_dentry", P.DebugFSBoolULongDentry))
    return std::move(E);
  if (P.DebugFSBoolULongDentry && !P.DebugFSOff)
    return failure("debugfs_bool_ulong_dentry requires debugfs off");
  if (auto *V = O->get("drm_debug")) {
    auto Mask = number(V, "drm_debug");
    if (!Mask)
      return Mask.takeError();
    P.DRMDebug = *Mask;
  }
  return P;
}

j::Object KernelDriverPolicy::report() const {
  j::Object O;
  if (USBDisabled)
    O["usb_disabled"] = *USBDisabled;
  if (FirmwareDriversOnly)
    O["firmware_drivers_only"] = *FirmwareDriversOnly;
  if (ProbeENOMEMLog)
    O["probe_enomem_log"] = *ProbeENOMEMLog;
  if (ProbeDeferredDebug)
    O["probe_deferred_debug"] = *ProbeDeferredDebug;
  if (HyperVInitialized)
    O["hyperv_initialized"] = *HyperVInitialized;
  if (DRMDebug)
    O["drm_debug"] = "0x" + llvm::utohexstr(*DRMDebug);
  if (DebugFSOff)
    O["debugfs"] = "off";
  if (DebugFSBoolULongDentry)
    O["debugfs_bool_ulong_dentry"] = *DebugFSBoolULongDentry;
  if (NoReschedule)
    O["need_resched"] = false;
  if (BottomHalves) {
    const auto &B = *BottomHalves;
    j::Object V{{"pending", 0},
                {"counter", "0x" + llvm::utohexstr(B.Counter)},
                {"enables", "0x" + llvm::utohexstr(B.Enables)},
                {"disables", "0x" + llvm::utohexstr(B.Disables)}};
    if (B.Offset)
      V["preempt_count_offset"] = B.Offset;
    if (B.PerCPUOffset)
      V["per_cpu_offset"] = "0x" + llvm::utohexstr(*B.PerCPUOffset);
    if (B.LockOffset)
      V["lock_offset"] = B.LockOffset;
    O["softirqs"] = std::move(V);
  }

  if (NoPCIDevices)
    O["pci_devices"] = "none";
  if (NoRCUCallbacks)
    O["rcu_callbacks"] = "none";
  if (NoMMUNotifierCallbacks)
    O["mmu_notifier_callbacks"] = "none";
  if (NoVGASwitcheroo)
    O["vga_switcheroo"] = "none";
  if (WMIGuids) {
    j::Array Guids;
    for (const auto &ID : *WMIGuids)
      Guids.emplace_back(ID);
    O["wmi_guids"] = std::move(Guids);
  }
  if (NoNetworkDevices)
    O["network_devices"] = "none";
  if (NoACPIDevices)
    O["acpi_devices"] = "none";
  if (NoACPITables)
    O["acpi_tables"] = "none";
  if (ACPIResourceChecksOff)
    O["acpi_resource_checks"] = "off";
  if (ACPIResourcesEnforced)
    O["acpi_resources_enforced"] = *ACPIResourcesEnforced;
  if (ACPIBacklight) {
    j::Object B{{"type", Backlights[ACPIBacklight->Type]}};
    if (ACPIBacklight->AutoDetect)
      B["auto_detect"] = *ACPIBacklight->AutoDetect;
    O["acpi_backlight"] = std::move(B);
  }
  if (CXLEinjOff)
    O["cxl_einj"] = "off";

  if (CXLBusQueue)
    O["cxl_bus_wq"] = "0x" + llvm::utohexstr(*CXLBusQueue);
  if (PointerIDsPending)
    O["pointer_ids"] = "pending";
  if (ExpireCompletionTimeouts) {
    O["completion_timeouts"] = "expire";
    O["expired_completions"] = "0x" + llvm::utohexstr(ExpiredCompletions);
  }
  if (Taint) {
    auto Hex = [](uint32_t V) { return "0x" + llvm::utohexstr(V); };
    O["taint"] = j::Object{{"initial", Hex(Taint->Initial)},
                           {"mask", Hex(Taint->Mask)},
                           {"panic_on_taint", Hex(Taint->PanicMask)},
                           {"panicked", Taint->Panicked}};
  }

  if (DeviceMemory.Status || ModuleParameters.Status) {
    j::Object Status, Checks;
    auto Add = [&](llvm::StringRef Name, const LockdownResult &R) {
      if (R.Status) {
        Status[Name] = *R.Status;
        Checks[Name] = "0x" + llvm::utohexstr(R.Checks);
      }
    };
    Add("dev_mem", DeviceMemory);
    Add("module_parameters", ModuleParameters);
    O["lockdown"] = std::move(Status);
    O["lockdown_checks"] = std::move(Checks);
  }

  if (!MissingSymbols.empty()) {
    j::Array Names;
    j::Object Counts;
    for (const auto &[Symbol, Count] : MissingSymbols) {
      Names.push_back(Symbol);
      Counts[Symbol] = "0x" + llvm::utohexstr(Count);
    }
    O["missing_symbols"] = std::move(Names);
    O["symbol_misses"] = std::move(Counts);
  }

  if (!SysfsLinks.empty()) {
    j::Array Links;
    for (const auto &L : SysfsLinks)
      Links.emplace_back(
          j::Object{{"parent", L.Parent},
                    {"name", L.Name},
                    {"address", "0x" + llvm::utohexstr(L.Address)},
                    {"present", L.Present},
                    {"remove_calls", "0x" + llvm::utohexstr(L.Attempts)}});
    O["sysfs_links"] = std::move(Links);
  }
  if (!IdleTimers.empty()) {
    j::Array Timers;
    for (const auto &T : IdleTimers)
      Timers.emplace_back(
          j::Object{{"symbol", T.Symbol},
                    {"offset", T.Offset},
                    {"size", T.Size},
                    {"address", "0x" + llvm::utohexstr(T.Address)},
                    {"checks", "0x" + llvm::utohexstr(T.Checks)}});
    O["idle_timers"] = std::move(Timers);
  }
  if (!IdleQueues.empty()) {
    j::Array Queues;
    for (uint64_t Q : IdleQueues)
      Queues.push_back("0x" + llvm::utohexstr(Q));
    O["idle_workqueues"] = std::move(Queues);
  }
  return O;
}

bool KernelDrivers::supportsI386Helper(llvm::StringRef Name) {
  if (ioRegionHelper(Name) || directoryHelper(Name) || platformHelper(Name) ||
      traceHelper(Name) || irqDomainHelper(Name) || irqActionHelper(Name) ||
      ttyHelper(Name) || usbHelper(Name) ||
      KernelDriverPolicy::deletesTimer(Name) || waitsForQueue(Name) ||
      Name == "alloc_workqueue" || Name == "alloc_workqueue_noprof" ||
      Name == "destroy_workqueue" || Name == "__register_blkdev" ||
      Name == "unregister_blkdev" || Name == "device_create" ||
      Name == "device_destroy" || Name == "__register_chrdev" ||
      Name == "__unregister_chrdev" || Name == "register_chrdev_region" ||
      Name == "unregister_chrdev_region" || Name == "alloc_chrdev_region" ||
      Name == "__class_register" || Name == "driver_for_each_device")
    return true;
  return llvm::any_of(Registrations, [&](const RegistrationAPI &API) {
    return API.supportsI386() && API.matches(Name);
  });
}

llvm::Error KernelDrivers::Record::readDependency(const j::Object &O) {
  if (O.get("dependency_id")) {
    auto ID = text(O, "dependency_id", execution_limit::NameBytes);
    if (!ID)
      return ID.takeError();
    Dependency = std::move(*ID);
  }
  return llvm::Error::success();
}

llvm::Expected<KernelDrivers> KernelDrivers::decode(const j::Value &Input) {
  const auto *List = Input.getAsArray();
  if (!List || List->empty() || List->size() > MaxRegistrations)
    return failure("driver_registrations requires a nonempty bounded array");
  KernelDrivers Result;
  for (const auto &V : *List) {
    const auto *O = V.getAsObject();
    if (!O)
      return failure("expected a driver registration object");
    if (O->get("usb_serial") || O->get("usb_heap") ||
        O->get("usb_serial_driver")) {
      if (auto E = Result.decodeUSB(*O))
        return std::move(E);
      continue;
    }
    if (O->get("tty_alloc") || O->get("tty")) {
      if (auto E = Result.decodeTTY(*O))
        return std::move(E);
      continue;
    }
    if (O->get("cpuhp")) {
      if (auto E = Result.decodeHotplug(*O))
        return std::move(E);
      continue;
    }
    if (O->get("platform_devices") || O->get("platform_drivers")) {
      if (auto E = Result.decodePlatformGroup(*O))
        return std::move(E);
      continue;
    }
    if (O->get("io_region")) {
      if (auto E = Result.decodeIORegion(*O))
        return std::move(E);
      continue;
    }
    if (O->get("net_device")) {
      if (auto E = Result.decodeNetDevice(*O))
        return std::move(E);
      continue;
    }

    if (O->get("pernet_device") || O->get("pernet_subsys")) {
      if (auto E = Result.decodePerNet(*O))
        return std::move(E);
      continue;
    }

    if (O->get("rhashtable")) {
      if (auto E = Result.decodeHashTable(*O))
        return std::move(E);
      continue;
    }

    if (O->get("proc_mkdir") || O->get("proc_net_mkdir") ||
        O->get("proc_create_net_single") || O->get("kobject_create_and_add")) {
      if (auto E = Result.decodeDirectory(*O))
        return std::move(E);
      continue;
    }
    if (O->get("platform_device") || O->get("platform_device_full")) {
      if (auto E = Result.decodePlatform(*O))
        return std::move(E);
      continue;
    }
    if (O->get("chrdev") || O->get("chrdev_region") || O->get("class_create") ||
        O->get("heap_class") || O->get("device_create")) {
      if (auto E = Result.decodeCharacter(*O))
        return std::move(E);
      continue;
    }
    if (O->get("trace_array")) {
      if (auto E = Result.decodeTrace(*O))
        return std::move(E);
      continue;
    }

    if (O->get("irq_action")) {
      if (auto E = Result.decodeIRQAction(*O))
        return std::move(E);
      continue;
    }

    if (O->get("irq_fwnode") || O->get("acpi_irq_domain")) {
      if (auto E = Result.decodeIRQ(*O))
        return std::move(E);
      continue;
    }

    if (O->get("workqueue") || O->get("block") || O->get("kmem_cache")) {
      if (auto E = Result.decodeResource(*O))
        return std::move(E);
      continue;
    }
    const auto *API = llvm::find_if(Registrations, [&](const auto &A) {
      return A.Order == ObjectOnly ? O->get(A.Kind) != nullptr
                                   : O->getString("bus") == A.Kind;
    });
    if (API == std::end(Registrations))
      return failure("unknown driver registration kind");
    const bool Object = API->Order == ObjectOnly;
    if (auto E = API->checkFields(*O))
      return std::move(E);
    auto Driver =
        text(*O, Object ? llvm::StringRef(API->Kind) : "driver", MaxNameBytes);
    if (!Driver)
      return Driver.takeError();
    Record R;
    R.Kind = API->Kind.str();
    R.Symbol = std::move(*Driver);
    if (auto E = R.readDependency(*O))
      return std::move(E);
    if (API->Kind == "device_driver") {
      auto Name = text(*O, "name", MaxNameBytes);
      if (!Name)
        return Name.takeError();
      auto Bus = text(*O, "bus_symbol", MaxNameBytes);
      if (!Bus)
        return Bus.takeError();
      R.Device = Record::DeviceDriver{std::move(*Name), std::move(*Bus)};
    }

    if (API->createsTransport()) {
      auto Handle = number(O->get("transport"), "transport");
      if (!Handle)
        return Handle.takeError();
      if (auto E = Result.checkHandle(*Handle, "SCSI transport"))
        return std::move(E);
      R.Transport = *Handle;
    } else if (!API->returnsVoid()) {
      auto Error = number(O->get("errno"), "errno");
      if (!Error)
        return Error.takeError();
      if (*Error > 4095)
        return failure("driver registration errno out of range");
      R.Error = static_cast<unsigned>(*Error);
    }
    if (O->get("unregister_after_error")) {
      if (!R.Error || (R.Kind != "pci" && R.Kind != "platform") ||
          O->getString("unregister_after_error") != "warn")
        return failure("unregister_after_error requires warn and a failed PCI "
                       "or platform driver");
      R.WarnAfterError = true;
    }
    if (O->get("device_walk")) {
      const auto *Walk = O->getObject("device_walk");
      if (!Walk || R.Error ||
          (R.Kind != "pci" && R.Kind != "usb" && R.Kind != "platform") ||
          Walk->getString("devices") != "none")
        return failure("device_walk requires a successful PCI, USB or platform "
                       "driver and no devices");
      if (auto E = keys(*Walk, {"devices", "callback", "device_driver_offset"}))
        return std::move(E);
      auto Callback = text(*Walk, "callback", MaxNameBytes);
      if (!Callback)
        return Callback.takeError();
      auto Offset =
          number(Walk->get("device_driver_offset"), "device_driver_offset");
      if (!Offset)
        return Offset.takeError();
      R.Walk = Record::EmptyDeviceWalk{std::move(*Callback), *Offset};
    }

    if (API->Kind == "target_fabric") {
      auto Name = text(*O, "name", 31);
      if (!Name)
        return Name.takeError();
      auto &F = R.Fabric.emplace();
      F.Name = std::move(*Name);
      if (O->get("alias")) {
        auto Alias = text(*O, "alias", 31);
        if (!Alias)
          return Alias.takeError();
        F.Alias = std::move(*Alias);
      }
    }

    if (API->Kind == "led_trigger_simple") {
      auto Name = text(*O, "name", MaxNameBytes);
      if (!Name)
        return Name.takeError();
      auto Handle = number(O->get("trigger"), "trigger");
      if (!Handle)
        return Handle.takeError();
      if (auto E = Result.checkHandle(*Handle, "LED trigger"))
        return std::move(E);
      R.Trigger = SimpleTrigger{std::move(*Name), *Handle};
    }
    if (API->Kind == "uart_driver")
      if (auto E = R.Serial.emplace(UART{}).decode(*O, Result, R.Error))
        return std::move(E);
    if (API->Kind == "genl_family")
      if (auto E = R.Family.emplace(GenlFamily{}).decode(*O, R.Error))
        return std::move(E);
    if (!API->Selector.empty())
      if (auto E =
              R.Selector.emplace(Protocol{}).decode(R.Kind, API->Selector, *O))
        return std::move(E);
    if (API->Kind == "sysfs_bin" || API->Kind == "driver_file") {
      auto Parent =
          text(*O, API->Kind == "driver_file" ? "pci_driver" : "parent_symbol",
               MaxNameBytes);
      if (!Parent)
        return Parent.takeError();
      auto Name = text(*O, "name", MaxNameBytes);
      if (!Name)
        return Name.takeError();
      if (*Name == "." || *Name == ".." || llvm::StringRef(*Name).contains('/'))
        return failure("expected one sysfs attribute name");
      if (API->Kind == "sysfs_bin") {
        auto Fn = text(*O, "read", MaxNameBytes);
        if (!Fn)
          return Fn.takeError();
        R.Attribute = BinaryAttribute{std::move(*Parent), std::move(*Name),
                                      std::move(*Fn)};
      } else {
        auto Offset =
            number(O->get("device_driver_offset"), "device_driver_offset");
        if (!Offset)
          return Offset.takeError();
        auto Mode = number(O->get("mode"), "mode");
        if (!Mode)
          return Mode.takeError();
        if (!*Mode || (*Mode & ~uint64_t(0666)) ||
            bool(*Mode & 0444) != bool(O->get("show")) ||
            bool(*Mode & 0222) != bool(O->get("store")))
          return failure(
              "driver_file mode requires matching show and store callbacks");
        auto &A = R.File.emplace(DriverFile{});
        A.PCI = std::move(*Parent);
        A.Name = std::move(*Name);
        A.Mode = static_cast<uint32_t>(*Mode);
        A.Offset = *Offset;
        if (O->get("show")) {
          auto Fn = text(*O, "show", MaxNameBytes);
          if (!Fn)
            return Fn.takeError();
          A.Show = std::move(*Fn);
        }
        if (O->get("store")) {
          auto Fn = text(*O, "store", MaxNameBytes);
          if (!Fn)
            return Fn.takeError();
          A.Store = std::move(*Fn);
        }
      }
    }
    if (API->Kind == "bus_notifier" || API->standaloneNotifier()) {
      auto &N = R.Notifier.emplace(NotifierBlock{});
      if (API->Kind == "bus_notifier") {
        auto Bus = text(*O, "bus_symbol", MaxNameBytes);
        if (!Bus)
          return Bus.takeError();
        N.Bus = std::move(*Bus);
      }
      auto Callback = text(*O, "callback", MaxNameBytes);
      if (!Callback)
        return Callback.takeError();
      N.Callback = std::move(*Callback);
    }
    if (API->Kind == "vsock") {
      auto Roles = number(O->get("features"), "features");
      if (!Roles)
        return Roles.takeError();
      if (!*Roles || *Roles > TransportRoles)
        return failure("invalid vsock transport features");
      R.Features = static_cast<uint32_t>(*Roles);
    }
    if (API->hasModuleName()) {
      auto Module = text(*O, "module_name", MaxNameBytes);
      if (!Module)
        return Module.takeError();
      R.ModuleName = std::move(*Module);
    } else if (O->get("module_name"))
      return failure("unexpected module_name for this driver registration");
    if (O->get("owner_offset")) {
      if (API->embeddedOwnerImport().empty())
        return failure(
            "owner_offset requires a one-argument driver registration");
      auto Offset = number(O->get("owner_offset"), "owner_offset");
      if (!Offset)
        return Offset.takeError();
      if (!*Offset)
        return failure("invalid driver owner_offset");
      R.OwnerOffset = *Offset;
    } else if (API->Order == DriverEmbeddedOwner)
      return failure("pnp registration requires owner_offset");
    if (O->get("owner_is_null")) {
      auto IsNull = O->getBoolean("owner_is_null");
      if (!R.OwnerOffset || !IsNull)
        return failure("owner_is_null requires owner_offset and a boolean");
      R.NullOwner = *IsNull;
    }
    // spi_unregister_driver is an inline wrapper around driver_unregister.
    // Its argument points at the embedded struct device_driver.
    if (API->Kind == "spi" || R.Device) {
      auto Offset = number(O->get("driver_offset"), "driver_offset");
      if (!Offset)
        return Offset.takeError();
      if (!*Offset && !R.Device)
        return failure("invalid SPI driver_offset");
      R.DriverOffset = *Offset;
    } else if (O->get("driver_offset"))
      return failure("driver_offset requires an SPI driver or device_driver");
    Result.Records.push_back(std::move(R));
  }
  return Result;
}

// Only the primary module's calls to the selected bus use observations.
// Code and data referenced from the linked kernel keep their real addresses.
llvm::Error
KernelDrivers::declareLinkedBuses(const modules::ModuleImage &Module,
                                  KernelImports &Imports) const {
  auto References = linuxModuleImports(Module.image());
  if (!References)
    return References.takeError();
  auto Declare = [&](llvm::StringRef Name, bool Required) -> llvm::Error {
    auto It = llvm::lower_bound(*References, Name,
                                [](const LinuxModuleImport &I,
                                   llvm::StringRef N) { return I.Name < N; });
    if (It == References->end() || It->Name != Name) {
      if (Required)
        return failure("missing linked bus registration import: " + Name);
      return llvm::Error::success();
    }
    if (!It->Branches || It->Addresses || It->Other)
      return failure("linked bus import requires direct calls: " + Name);
    Imports.Declarations.try_emplace(Name,
                                     KernelImport{ImportKind::BusFunction});
    return llvm::Error::success();
  };
  for (const auto &R : Records) {
    const auto *API = registrationAPI(R.Kind);
    if (!R.Dependency.empty())
      return failure(
          "kernel_id supports only primary module driver registrations");
    if (API == std::end(Registrations) || API->Order == ObjectOnly || R.Walk ||
        R.WarnAfterError)
      return failure("kernel_id supports only bus driver registrations without "
                     "device_walk or unregister_after_error");
    if (auto E = Declare(R.OwnerOffset ? API->embeddedOwnerImport()
                                       : llvm::StringRef(API->Register),
                         true))
      return E;
    if (auto E = Declare(API->Unregister, false))
      return E;
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::bind(const KernelDriverModules &Modules,
                                const std::optional<KernelDriverPolicy> &Policy,
                                unsigned MappingBits) {
  const auto &Image = Modules.Primary.Image;
  const auto &Layout = Modules.Primary.Layout;
  const bool I386 = Image.image().Arch == Arch::X86;
  const unsigned WordSize = I386 ? 4 : 8;
  if (auto E = bindPlatformViews(Policy, WordSize))
    return E;
  if (auto E = bindIORegions(Layout, I386, MappingBits))
    return E;
  if (I386 && llvm::any_of(Records, [](const Record &R) {
        if (const auto *C = std::get_if<SlabCache>(&R.Resource))
          return C->ArgsSize.has_value();
        if (std::holds_alternative<IORegion>(R.Resource) ||
            std::holds_alternative<Directory>(R.Resource) ||
            std::holds_alternative<Workqueue>(R.Resource) ||
            std::holds_alternative<TraceInstance>(R.Resource) ||
            std::holds_alternative<IRQController>(R.Resource) ||
            std::holds_alternative<IRQAction>(R.Resource) || R.usbResource() ||
            std::holds_alternative<TTYAllocation>(R.Resource) ||
            std::holds_alternative<TTYRegistration>(R.Resource) ||
            std::holds_alternative<PlatformDevice>(R.Resource) ||
            std::holds_alternative<PlatformGroup>(R.Resource) ||
            std::holds_alternative<CharacterDevice>(R.Resource) ||
            std::holds_alternative<ClassDevice>(R.Resource) ||
            std::holds_alternative<BlockDevice>(R.Resource))
          return false;
        const auto *API = registrationAPI(R.Kind);
        return R.namedResource() || API == std::end(Registrations) ||
               !API->supportsI386();
      }))
    return failure("unsupported i386 driver registration");
  auto Module = resolve(Image, Layout, "__this_module", WordSize);
  if (!Module)
    return Module.takeError();
  Owner = Module->Address;
  if (Policy)
    for (auto Queue : Policy->IdleQueues)
      if (auto E = checkHandle(Queue, "idle workqueue"))
        return E;
  for (auto &R : Records) {
    if (I386 && R.handle().value_or(0) >= uint64_t(UINT32_MAX) - 4094)
      return failure("invalid i386 driver resource handle");
    if (const auto *D = std::get_if<Directory>(&R.Resource);
        D && I386 && D->Parent >= uint64_t(UINT32_MAX) - 4094)
      return failure("invalid i386 directory parent handle");
    if (auto *D = std::get_if<NetDevice>(&R.Resource)) {
      if ((Policy && Policy->NoNetworkDevices) ||
          llvm::any_of(Records, [](const Record &X) {
            return X.Kind == "netdevice_notifier";
          }))
        return failure(
            "net_device requires a separate network device registry");
      auto Setup = resolveFunction(Image, Layout, D->Setup, "net_device setup");
      if (!Setup)
        return Setup.takeError();
      auto TX =
          resolveFunction(Image, Layout, D->Transmit, "net_device transmit");
      if (!TX)
        return TX.takeError();
      auto Ops = resolve(Image, Layout, D->Operations);
      if (!Ops)
        return Ops.takeError();
      if (Ops->Size != D->L.OpsSize || *Setup == *TX)
        return failure("net_device_ops size or callback mismatch");
      const auto &Imports = Layout.DeclaredImports;
      auto Net = Imports.find("init_net");
      if (Net == Imports.end() || Net->second.Kind != ImportKind::Data)
        return failure("net_device requires init_net data");
      auto Mac = Imports.find("eth_mac_addr"),
           Valid = Imports.find("eth_validate_addr");
      if (Mac == Imports.end() || Valid == Imports.end() ||
          Mac->second.Kind != ImportKind::Opaque ||
          Valid->second.Kind != ImportKind::Opaque)
        return failure("net_device requires opaque Ethernet address helpers");
      D->Function = *Setup;
      D->TransmitAddress = *TX;
      D->Ops = Ops->Address;
      D->SetMAC = Mac->second.Address;
      D->Validate = Valid->second.Address;
      D->Net = Net->second.Address;
      R.Size = D->L.Size;
    }

    // A dependency may have objects with the same names as those of
    // the main module. Resolve the module owner and object as a pair.
    const auto *Source = Modules.lookup(R.Dependency);
    if (!Source)
      return failure(
          "driver dependency_id must name a dependency_lifecycle module");
    Object RegistrationModule = *Module;
    if (!R.Dependency.empty()) {
      auto M =
          resolve(Source->Image, Source->Layout, "__this_module", WordSize);
      if (!M)
        return M.takeError();
      RegistrationModule = *M;
    }
    R.RegistrationOwner = RegistrationModule.Address;
    if (auto *Action = std::get_if<IRQAction>(&R.Resource)) {
      if (I386 && (Action->Device > UINT32_MAX - 4095 ||
                   Action->DevID > UINT32_MAX - 4095))
        return failure("invalid i386 IRQ device or dev_id");
      if (!Action->DevIDSymbol.empty()) {
        auto Data =
            resolve(Source->Image, Source->Layout, Action->DevIDSymbol, 1);
        if (!Data)
          return Data.takeError();
        Action->DevID = Data->Address;
      }
      for (auto *Method : {&Action->Handler, &Action->Thread}) {
        if (Method->Symbol.empty())
          continue;
        auto Address = resolveFunction(Source->Image, Source->Layout,
                                       Method->Symbol, "IRQ");
        if (!Address)
          return Address.takeError();
        Method->Address = *Address;
      }
      continue;
    }
    if (auto *D = std::get_if<Directory>(&R.Resource); D && D->File) {
      auto F = resolveFunction(Source->Image, Source->Layout, D->File->Show,
                               "network proc show");
      if (!F)
        return F.takeError();
      D->File->Address = *F;
    }
    if (auto *P = std::get_if<PerNet>(&R.Resource)) {
      const auto &M = Source->Image;
      const auto &L = Source->Layout;
      auto Ops = resolve(M, L, R.Symbol);
      if (!Ops)
        return Ops.takeError();
      if ((Ops->Size != 64 && Ops->Size != 72) ||
          objectsOverlap(*Ops, RegistrationModule))
        return failure("invalid pernet_operations or ID object layout");
      if (P->ID) {
        auto Slot = resolve(M, L, P->IDSymbol, 4);
        if (!Slot)
          return Slot.takeError();
        if (Slot->Size != 4 || objectsOverlap(*Ops, *Slot) ||
            objectsOverlap(*Slot, RegistrationModule))
          return failure("invalid pernet_operations or ID object layout");
        P->IDAddress = Slot->Address;
      }
      if (!P->Init.empty()) {
        auto Init = resolveFunction(M, L, P->Init, "pernet init");
        if (!Init)
          return Init.takeError();
        P->InitAddress = *Init;
      }
      auto Exit = resolveFunction(M, L, P->Exit, "pernet exit");
      if (!Exit)
        return Exit.takeError();
      auto Net = L.DeclaredImports.find("init_net");
      if (P->NetSize) {
        if (!P->ProcNet || Net != L.DeclaredImports.end() ||
            Layout.DeclaredImports.contains("init_net"))
          return failure("pernet net_size requires a proc_net_mkdir record and "
                         "no init_net import");
      } else {
        if (Net == L.DeclaredImports.end() ||
            Net->second.Kind != ImportKind::Data || !Net->second.Writable ||
            Net->second.Size < P->GenOffset + 8)
          return failure(
              P->ID ? "pernet requires a writable init_net prefix including gen"
                    : "pernet requires writable init_net data");
        P->Net = Net->second.Address;
      }
      R.Address = Ops->Address;
      R.Size = Ops->Size;
      P->ExitAddress = *Exit;
    }

    if (auto *T = std::get_if<EmptyHashTable>(&R.Resource)) {
      auto Object = resolve(Image, Layout, R.Symbol);
      if (!Object)
        return Object.takeError();
      auto Params = resolve(Image, Layout, T->Parameters);
      if (!Params)
        return Params.takeError();
      if ((Object->Size != 72 + T->WorkSize + 32 &&
           Object->Size != 72 + T->WorkSize + 48) ||
          Params->Size != 40 ||
          (Object->Address < Params->Address + Params->Size &&
           Params->Address < Object->Address + Object->Size))
        return failure("invalid rhashtable or rhashtable_params layout");
      R.Address = Object->Address;
      R.Size = Object->Size;
      T->ParamAddress = Params->Address;
    }

    if (auto *I = std::get_if<IRQController>(&R.Resource); I && I->isDomain()) {
      auto Ops = resolve(Image, Layout, R.Symbol, WordSize);
      if (!Ops)
        return Ops.takeError();
      if (Ops->Size != 10 * WordSize && Ops->Size != 11 * WordSize)
        return failure("unsupported irq_domain_ops layout");
      R.Address = Ops->Address;
      R.Size = Ops->Size;
      for (auto &M : I->Methods) {
        auto A = resolveFunction(Image, Layout, M.Symbol, "interrupt domain");
        if (!A)
          return A.takeError();
        M.Address = *A;
      }
    }

    if (auto *H = std::get_if<HotplugState>(&R.Resource)) {
      if (!H->Startup.empty()) {
        auto A =
            resolveFunction(Image, Layout, H->Startup, "CPU hotplug startup");
        if (!A)
          return A.takeError();
        H->Start = *A;
      }
      if (!H->Teardown.empty()) {
        auto A =
            resolveFunction(Image, Layout, H->Teardown, "CPU hotplug teardown");
        if (!A)
          return A.takeError();
        H->Stop = *A;
      }
    }
    if (const auto *A = std::get_if<TTYAllocation>(&R.Resource);
        A && A->I386 != I386)
      return failure("TTY layout does not match the guest pointer width");
    if (auto *T = std::get_if<TTYRegistration>(&R.Resource)) {
      auto Ops = resolve(Image, Layout, T->Operations, WordSize);
      if (!Ops)
        return Ops.takeError();
      if (Ops->Address < Owner + Module->Size &&
          Owner < Ops->Address + Ops->Size)
        return failure("TTY operations overlap __this_module");
      T->Ops = Ops->Address;
    }
    if (auto *G = std::get_if<PlatformGroup>(&R.Resource)) {
      if (!R.Symbol.empty()) {
        auto Array = resolve(Image, Layout, R.Symbol, WordSize);
        if (!Array)
          return Array.takeError();
        if (Array->Size % WordSize ||
            Array->Size / WordSize < G->Members.size() ||
            (Array->Address < Owner + Module->Size &&
             Owner < Array->Address + Array->Size))
          return failure("invalid platform pointer array");
        R.Address = Array->Address;
        R.Size = Array->Size;
      }
      for (auto &M : G->Members) {
        auto Object = resolve(Image, Layout, M.Symbol, WordSize);
        if (!Object)
          return Object.takeError();
        if ((Object->Address < Owner + Module->Size &&
             Owner < Object->Address + Object->Size) ||
            R.overlaps(Object->Address, Object->Size))
          return failure("overlapping platform objects");
        M.Address = Object->Address;
        M.Size = Object->Size;
      }
    }
    if (auto *P = std::get_if<PlatformDevice>(&R.Resource); P && P->Count) {
      // i386 can have 64-bit resource_size_t. Some Android kernels
      // reserve another four u64s at the end of struct resource.
      if (!P->ResourceSize)
        P->ResourceSize = 8 * WordSize;
      if (P->ResourceSize != 8 * WordSize &&
          P->ResourceSize != (I386 ? 40u : 96u))
        return failure("invalid platform resource array");
      if (!P->Ports.empty()) {
        // A stack array has no ELF symbol. The helper checks its full
        // contents at the moment of transfer.
        const unsigned Bits = P->ResourceSize == 32 ? 32 : 64;
        if ((RegionBits && RegionBits != Bits) ||
            (MappingBits && MappingBits != Bits))
          return failure("inconsistent platform resource_size_t width");
        RegionBits = Bits;
      } else {
        auto Object = resolve(Image, Layout, P->Resources, WordSize);
        if (!Object)
          return Object.takeError();
        if (Object->Size != uint64_t(P->Count) * P->ResourceSize ||
            (Object->Address < Owner + Module->Size &&
             Owner < Object->Address + Object->Size))
          return failure("invalid platform resource array");
        R.Address = Object->Address;
        R.Size = Object->Size;
      }
    }
    if (auto *C = std::get_if<CharacterDevice>(&R.Resource)) {
      if (!C->Operations.empty() || !C->Output.empty()) {
        auto Object =
            resolve(Image, Layout, C->region() ? C->Output : C->Operations,
                    C->region() ? 4 : WordSize);
        if (!Object)
          return Object.takeError();
        if ((C->region() && Object->Size != 4) ||
            (Object->Address < Owner + Module->Size &&
             Owner < Object->Address + Object->Size))
          return failure("invalid character device data object");
        if (C->region())
          C->OutputAddress = Object->Address;
        else
          R.Address = Object->Address;
      }
    }
    if (auto &C = R.DynamicClass) {
      if (I386)
        return failure("heap_class requires LP64");
      auto Release =
          resolveFunction(Image, Layout, C->ClassRelease, "heap_class release");
      if (!Release)
        return Release.takeError();
      C->Release = *Release;
      if (!C->DevRelease.empty()) {
        auto Dev = resolveFunction(Image, Layout, C->DevRelease,
                                   "heap_class dev_release");
        if (!Dev)
          return Dev.takeError();
        if (*Dev == C->Release)
          return failure("heap_class release callbacks alias");
        C->DevFunction = *Dev;
      }
      continue;
    }
    if (R.namedResource() && !R.usbResource())
      continue;
    if (std::holds_alternative<USBHeap>(R.Resource)) {
      if (R.DriverOffset % WordSize || R.Size % WordSize ||
          R.DriverOffset + 3 * WordSize > R.Size)
        return failure("invalid USB driver size or embedded device_driver");
      continue;
    }
    auto Driver = resolve(Source->Image, Source->Layout, R.Symbol, WordSize);
    if (!Driver)
      return Driver.takeError();
    if (objectsOverlap(*Driver, RegistrationModule))
      return failure("driver registration overlaps __this_module");
    if (auto &D = R.Device) {
      if (R.DriverOffset % WordSize || R.DriverOffset > Driver->Size ||
          Driver->Size - R.DriverOffset < 3 * WordSize)
        return failure("invalid device_driver prefix or driver_offset");
      auto Bus = llvm::find_if(Records, [&](const Record &B) {
        return B.Kind == "bus_type" && B.Symbol == D->Bus &&
               B.Dependency == R.Dependency && B.Address;
      });
      if (Bus == Records.end())
        return failure(
            "device_driver requires an earlier bus_type in the same module");
      if (Driver->Address < Bus->Address + Bus->Size &&
          Bus->Address < Driver->Address + Driver->Size)
        return failure("device_driver overlaps its bus_type");
      D->BusAddress = Bus->Address;
    }
    if (R.Fabric && Driver->Size < WordSize * 3)
      return failure(
          "target_fabric requires the target_core_fabric_ops prefix");
    if (R.File) {
      auto &A = *R.File;
      // The ordinary attribute prefix is two words. CONFIG_DEBUG_LOCK_ALLOC
      // adds 24 bytes to it in the supported LP64 kernels.
      if (Driver->Size != 4 * WordSize && (I386 || Driver->Size != 56))
        return failure("unexpected driver_attribute size");
      auto PCI = resolve(Image, Layout, A.PCI, WordSize);
      if (!PCI)
        return PCI.takeError();
      if (!A.Offset || A.Offset % WordSize || A.Offset > PCI->Size - WordSize)
        return failure("invalid PCI device_driver_offset");
      A.Parent = PCI->Address;
      if (!A.Show.empty()) {
        auto Fn = resolveFunction(Image, Layout, A.Show, "driver_file show");
        if (!Fn)
          return Fn.takeError();
        A.ShowFunction = *Fn;
      }
      if (!A.Store.empty()) {
        auto Fn = resolveFunction(Image, Layout, A.Store, "driver_file store");
        if (!Fn)
          return Fn.takeError();
        A.StoreFunction = *Fn;
      }
    }
    if (R.Attribute) {
      auto &A = *R.Attribute;
      if (Driver->Size != 56 && Driver->Size != 64 && Driver->Size != 72 &&
          Driver->Size != 88 && Driver->Size != 96)
        return failure("expected LP64 sysfs bin_attribute");
      auto It = Layout.DeclaredImports.find(A.ParentSymbol);
      if (It == Layout.DeclaredImports.end() ||
          It->second.Kind != ImportKind::Data || It->second.Size < 8)
        return failure("sysfs parent_symbol requires imported pointer data");
      A.ParentSlot = It->second.Address;
      if (A.ReadCallback == "sysfs_bin_attr_simple_read") {
        auto F = Layout.DeclaredImports.find(A.ReadCallback);
        if (F == Layout.DeclaredImports.end() ||
            F->second.Kind != ImportKind::Function)
          return failure(
              "sysfs_bin_attr_simple_read requires a function import");
        A.Function = F->second.Address;
      } else {
        auto F =
            resolveFunction(Image, Layout, A.ReadCallback, "sysfs binary read");
        if (!F)
          return F.takeError();
        A.Function = *F;
      }
    }
    if (R.Trigger && Driver->Size != WordSize)
      return failure("led_trigger_simple requires a pointer slot");
    if (R.Serial)
      if (auto E = R.Serial->bind(Driver->Size, WordSize))
        return E;
    if (R.Family)
      if (auto E = R.Family->bind(Driver->Size, WordSize))
        return E;
    if (R.Selector) {
      auto &P = *R.Selector;
      if (R.Kind == "textsearch") {
        if (Driver->Size != 9 * WordSize)
          return failure("expected nine-word ts_ops");
        for (auto &Callback : P.Search) {
          if (Callback.Symbol.empty())
            continue;
          auto Fn =
              resolveFunction(Image, Layout, Callback.Symbol, Callback.Field);
          if (!Fn)
            return Fn.takeError();
          Callback.Address = *Fn;
        }
      }
      if (!P.Callback.empty()) {
        auto Fn =
            resolveFunction(Image, Layout, P.Callback,
                            R.Kind == "lowpan_nhc"    ? "6LoWPAN ID setup"
                            : R.Kind == "packet_type" ? "packet receive"
                                                      : "protocol create");
        if (!Fn)
          return Fn.takeError();
        P.Function = *Fn;
      }
      if (R.Kind == "lowpan_nhc" &&
          Driver->Size != (P.Callback.empty() ? 48 : 96))
        return failure("lowpan_nhc layout does not match id_setup");
      if (R.Kind == "packet_type" && Driver->Size != 72 && Driver->Size != 104)
        return failure("expected LP64 packet_type");
      if (R.Kind == "proto" && !knownSocketProtocolSize(Driver->Size))
        return failure("expected LP64 proto");
      if (P.CAN) {
        auto &C = *P.CAN;
        if (Driver->Size != 24)
          return failure("expected LP64 can_proto");
        auto Ops = resolve(Image, Layout, C.Operations);
        if (!Ops)
          return Ops.takeError();
        if (Ops->Size != 224 && Ops->Size != 240 && Ops->Size != 256 &&
            Ops->Size != 264)
          return failure("expected LP64 proto_ops");
        auto Socket = resolve(Image, Layout, C.Transport);
        if (!Socket)
          return Socket.takeError();
        if (!knownSocketProtocolSize(Socket->Size))
          return failure("expected LP64 proto");
        if (objectsOverlap(*Ops, *Socket) || objectsOverlap(*Driver, *Ops) ||
            objectsOverlap(*Driver, *Socket) || objectsOverlap(*Module, *Ops) ||
            objectsOverlap(*Module, *Socket))
          return failure("overlapping CAN registration objects");
        C.OpsAddress = Ops->Address;
        C.OpsSize = Ops->Size;
        C.Address = Socket->Address;
        C.Size = Socket->Size;
      }
      if (R.Kind == "sock_family" && Driver->Size != 24)
        return failure("expected LP64 net_proto_family");
      if (R.Kind == "p9_transport" && Driver->Size != 96 && Driver->Size != 104)
        return failure("expected LP64 p9_trans_module");
      if (R.Kind == "sock_diag" && Driver->Size != 32 && Driver->Size != 40)
        return failure("expected LP64 sock_diag_handler");
      else if (R.Kind == "ppp_compressor" && Driver->Size != 128)
        return failure("expected LP64 PPP compressor");
      else if (R.Kind == "tty_ldisc" && Driver->Size != 144 &&
               Driver->Size != 152 && Driver->Size != 160)
        return failure("expected LP64 tty_ldisc_ops");
    }
    if (R.Notifier) {
      if (Driver->Size != 3 * WordSize)
        return failure("unexpected notifier_block size");
      auto &N = *R.Notifier;
      if (!N.Bus.empty()) {
        auto It = Layout.DeclaredImports.find(N.Bus);
        if (It == Layout.DeclaredImports.end() ||
            It->second.Kind == ImportKind::Function ||
            It->second.Kind == ImportKind::PerCPU)
          return failure("bus notifier requires an imported bus object: " +
                         N.Bus);
        N.BusAddress = It->second.Address;
      } else if (R.Kind == "netdevice_notifier" &&
                 (!Policy || !Policy->NoNetworkDevices)) {
        // Only netdevice registration replays existing devices. The IPv4
        // and IPv6 address helpers just link the separate notifier chains.
        return failure(
            "netdevice_notifier requires driver_policy.network_devices=none");
      }
      auto Function = resolveFunction(Source->Image, Source->Layout, N.Callback,
                                      N.Bus.empty() ? llvm::StringRef(R.Kind)
                                                    : "bus notifier");
      if (!Function)
        return Function.takeError();
      N.Function = *Function;
    }
    if (auto *G = std::get_if<USBGroup>(&R.Resource)) {
      if (Driver->Size != WordSize * (G->Drivers.size() + 1))
        return failure("unexpected USB serial driver array size");
      auto Table = resolve(Image, Layout, G->IDs, WordSize);
      if (!Table)
        return Table.takeError();
      const unsigned IDSize = I386 ? 24 : 32;
      if (Table->Size % IDSize || objectsOverlap(*Table, *Driver) ||
          objectsOverlap(*Table, RegistrationModule))
        return failure(
            "expected a separate USB ID table with guest-width entries");
      G->Table = Table->Address;
      for (auto &M : G->Drivers) {
        auto Item = resolve(Image, Layout, M.Symbol, WordSize);
        if (!Item)
          return Item.takeError();
        if ((Item->Address < Owner + Module->Size &&
             Owner < Item->Address + Item->Size) ||
            (Item->Address < Table->Address + Table->Size &&
             Table->Address < Item->Address + Item->Size) ||
            (Item->Address < Driver->Address + Driver->Size &&
             Driver->Address < Item->Address + Item->Size))
          return failure("overlapping USB serial objects");
        for (const auto &P : G->Drivers)
          if (P.Address && Item->Address < P.Address + P.Size &&
              P.Address < Item->Address + Item->Size)
            return failure("overlapping USB serial drivers");
        M.Address = Item->Address;
        M.Size = Item->Size;
      }
    }
    if (auto *C = std::get_if<USBChild>(&R.Resource)) {
      if (R.DriverOffset % WordSize || C->ParentOffset % WordSize ||
          R.DriverOffset + 3 * WordSize > C->ParentOffset)
        return failure("invalid USB driver link offset");
      if (C->ParentOffset > Driver->Size - WordSize)
        return failure("USB parent pointer outside serial driver");
      auto Bus = resolve(Image, Layout, C->Bus, WordSize);
      if (!Bus)
        return Bus.takeError();
      C->BusAddress = Bus->Address;
      if (!C->Attribute.empty()) {
        auto A = resolve(Image, Layout, C->Attribute, WordSize);
        if (!A)
          return A.takeError();
        if (A->Address == Driver->Address || A->Address == Owner ||
            A->Address == C->BusAddress)
          return failure("expected a separate driver attribute");
        C->AttributeAddress = A->Address;
      }
    }
    if (R.DriverOffset % WordSize)
      return failure("invalid SPI driver_offset");
    if (R.OwnerOffset % WordSize)
      return failure("invalid driver owner_offset");
    if (R.DriverOffset > Driver->Size - WordSize)
      return failure("driver_offset is outside the SPI object");
    if (R.OwnerOffset > Driver->Size - WordSize)
      return failure("owner_offset is outside the driver object");
    if (auto &W = R.Walk) {
      if (W->Offset % WordSize || W->Offset > Driver->Size - WordSize)
        return failure(
            "device_walk offset is outside the driver object or misaligned");
      auto Entry = resolveFunction(Source->Image, Source->Layout, W->Callback,
                                   "device_walk callback");
      if (!Entry)
        return Entry.takeError();
      W->Function = *Entry;
    }

    R.Address = Driver->Address;
    R.Size = Driver->Size;
  }
  return llvm::Error::success();
}

bool KernelDrivers::Record::overlaps(uint64_t Start, uint64_t Length) const {
  if (Selector && Selector->CAN) {
    const auto &C = *Selector->CAN;
    if ((Start < C.Address + C.Size && C.Address < Start + Length) ||
        (Start < C.OpsAddress + C.OpsSize && C.OpsAddress < Start + Length))
      return true;
  }
  if (const auto *G = std::get_if<PlatformGroup>(&Resource)) {
    if (Address && Start < Address + Size && Address < Start + Length)
      return true;
    return llvm::any_of(G->Members, [&](const auto &M) {
      return M.Address && !M.Released && Start < M.Address + M.Size &&
             M.Address < Start + Length;
    });
  }
  if (const auto *G = std::get_if<USBGroup>(&Resource))
    if (llvm::any_of(G->Drivers, [&](const auto &D) {
          return Start < D.Address + D.Size && D.Address < Start + Length;
        }))
      return true;
  return (!namedResource() || usbResource() ||
          std::holds_alternative<IRQController>(Resource)) &&
         Address && Start < Address + Size && Address < Start + Length;
}

bool KernelDrivers::overlaps(uint64_t Address, uint64_t Size) const {
  return llvm::any_of(Records,
                      [&](const auto &R) { return R.overlaps(Address, Size); });
}

bool KernelDeferredWork::overlaps(uint64_t Address, uint64_t Size) const {
  return llvm::any_of(Items, [&](const auto &W) {
    return Address < W.Address + W.Size && W.Address < Address + Size;
  });
}

llvm::Error KernelDriverPolicy::bindTimers(const modules::ModuleImage &Image,
                                           const KernelLayout &Layout,
                                           const KernelServices &Services) {
  const bool I386 = Image.image().Arch == Arch::X86;
  const unsigned W = I386 ? 4 : 8;
  auto Module = resolve(Image, Layout, "__this_module", W);
  if (!Module)
    return Module.takeError();
  for (auto [I, T] : llvm::enumerate(IdleTimers)) {
    // timer_list without lockdep. Android can reserve two trailing u64s.
    if (T.Offset % W || (T.Size != 5 * W && (I386 || T.Size != 56)))
      return failure("invalid idle timer offset or size");
    auto Obj = resolve(Image, Layout, T.Symbol, W);
    if (!Obj)
      return Obj.takeError();
    if (T.Offset > Obj->Size || T.Size > Obj->Size - T.Offset)
      return failure("idle timer outside its module object");
    T.Address = Obj->Address + T.Offset;
    if ((T.Address < Module->Address + Module->Size &&
         Module->Address < T.Address + T.Size) ||
        Services.Drivers.overlaps(T.Address, T.Size) ||
        Services.DeferredWork.overlaps(T.Address, T.Size))
      return failure("idle timer overlaps another module resource");
    for (const auto &Other : llvm::ArrayRef(IdleTimers).take_front(I))
      if (T.Address < Other.Address + Other.Size &&
          Other.Address < T.Address + T.Size)
        return failure("overlapping idle timers");
  }
  return llvm::Error::success();
}

llvm::Expected<uint64_t>
KernelDriverPolicy::deleteIdleTimer(ExecutionBackend &CPU, uint64_t Address,
                                    uint64_t &Transferred) {
  // A driver can clean up a zero-initialized timer even when no probe ran.
  // Require the complete idle object on every call, including KABI reserves.
  auto T = llvm::find_if(
      IdleTimers, [&](const auto &Item) { return Item.Address == Address; });
  if (T == IdleTimers.end())
    return failure("no matching idle timer");
  auto Access = CPU.canAccess(Address, T->Size, Read | Write);
  if (!Access)
    return Access.takeError();
  if (!*Access)
    return failure("idle timer requires writable guest data");
  const unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  for (unsigned I = 0; I < T->Size; I += W) {
    auto Value = readKernelPointer(CPU, Address + I, Transferred, "timer_list");
    if (!Value)
      return Value.takeError();
    if (*Value)
      return failure("idle timer must remain zero-initialized");
  }
  ++T->Checks;
  return 0;
}

llvm::Error KernelTimers::bind(const KernelDriverModules &Modules,
                               KernelServices &Services,
                               ExecutionBackend &CPU) {
  const auto &[Image, Layout] = Modules.Primary;
  auto Module = resolve(Image, Layout, "__this_module", Word);
  if (!Module)
    return Module.takeError();
  for (auto [I, T] : llvm::enumerate(Items)) {
    if (T.Work) {
      const auto *Source = Modules.lookup(T.Work->Dependency);
      if (!Source)
        return failure("delayed_work dependency_id must name a "
                       "dependency_lifecycle module");
      auto F = Source->Layout.DeclaredImports.find(T.Function);
      if (F == Source->Layout.DeclaredImports.end() ||
          F->second.Kind != ImportKind::Function)
        return failure(
            "delayed_work requires delayed_work_timer_fn as a function import");
      auto Address = Services.DeferredWork.bindTimer(
          T.Symbol, T.Work->Dependency, Word, Size,
          T.Initialized ? F->second.Address : 0, T.initialFlags());
      if (!Address)
        return Address.takeError();
      T.Callback = F->second.Address;
      T.Address = *Address;
      if (T.Initialized) {
        // The separately mapped container is materialized after binding.
        T.State.Function = T.Callback;
        T.State.Flags = T.initialFlags();
        continue;
      }
      if (T.Static) {
        T.State.Next = PoisonDelta + StaticEntry;
        T.State.Function = T.Callback;
        T.State.Flags = T.initialFlags();
      }
      auto Expiry = inspect(Services, CPU, T);
      if (!Expiry)
        return Expiry.takeError();
      continue;
    }
    if (T.NetOffset) {
      auto Owner =
          Services.Drivers.perNetTimerOwner(Modules, *T.NetOffset, Size);
      if (!Owner)
        return Owner.takeError();
      auto F = resolveFunction((*Owner)->Image, (*Owner)->Layout, T.Function,
                               "pernet timer");
      if (!F)
        return F.takeError();
      T.Callback = *F;
      continue;
    }
    auto Data = resolve(Image, Layout, T.Symbol, Word);
    if (!Data)
      return Data.takeError();
    if (Data->Size != Size)
      return failure("timer_list size mismatch: " + llvm::Twine(T.Symbol));
    T.Address = Data->Address;
    auto Overlap = [&](uint64_t A, uint64_t N) {
      return A < T.Address + Size && T.Address < A + N;
    };
    if (Overlap(Module->Address, Module->Size) ||
        Services.Drivers.overlaps(T.Address, Size) ||
        Services.DeferredWork.overlaps(T.Address, Size))
      return failure("timer overlaps another module resource");
    if (const auto &P = Services.DriverPolicy)
      for (const auto &Idle : P->IdleTimers)
        if (Overlap(Idle.Address, Idle.Size))
          return failure("timer overlaps an idle timer");
    for (const auto &Other : llvm::ArrayRef(Items).take_front(I))
      if (!Other.NetOffset && Overlap(Other.Address, Size))
        return failure("overlapping module timers");
    auto F = resolveFunction(Image, Layout, T.Function, "timer");
    if (!F)
      return F.takeError();
    T.Callback = *F;
    if (T.Static) {
      T.State.Next = PoisonDelta + StaticEntry;
      T.State.Function = T.Callback;
    }
    auto Expiry = inspect(Services, CPU, T);
    if (!Expiry)
      return Expiry.takeError();
    if (*Expiry)
      return failure("expected an initially zero timer expiry");
  }
  return llvm::Error::success();
}

llvm::Error KernelThread::bind(const modules::ModuleImage &Image,
                               const KernelLayout &Layout) {
  auto F = resolveFunction(Image, Layout, Function, "kernel_thread");
  if (!F)
    return F.takeError();
  Entry = *F;
  if (Image.image().Arch == Arch::AArch64 &&
      (Entry % 4 || !Layout.executable(Entry, 4)))
    return failure("invalid arm64 kernel_thread entry");
  if (!DataSymbol.empty()) {
    auto D = resolve(Image, Layout, DataSymbol, 1);
    if (!D)
      return D.takeError();
    Data = D->Address;
  }
  if (!WakeSymbol.empty()) {
    auto W = resolve(Image, Layout, WakeSymbol);
    if (!W)
      return W.takeError();
    const unsigned Width = Image.image().Arch == Arch::X86 ? 4 : 8;
    if (W->Size != 3 * Width || W->Address % Width)
      return failure("kernel_thread requires an aligned wait queue head");
    QueueAddress = W->Address;
  }
  return llvm::Error::success();
}

llvm::Error KernelDeferredWork::bind(const KernelDriverModules &Modules,
                                     const KernelDrivers &Drivers) {
  const unsigned Width =
      Modules.Primary.Image.image().Arch == Arch::X86 ? 4 : 8;
  for (size_t I = 0; I != Items.size(); ++I) {
    auto &W = Items[I];
    const auto *Source = Modules.lookup(W.Dependency);
    if (!Source)
      return failure("deferred_work dependency_id must name a "
                     "dependency_lifecycle module");
    const auto &[Image, Layout] = *Source;
    auto Owner = Image.lookupSymbol("__this_module");
    if (!Owner)
      return Owner.takeError();
    std::optional<Object> Module;
    if (*Owner) {
      auto M = resolve(Image, Layout, "__this_module", Width);
      if (!M)
        return M.takeError();
      Module = *M;
    }
    if (Width == 4 && W.Queue >= uint64_t(UINT32_MAX) - 4094)
      return failure("invalid i386 deferred work queue");
    if (W.Owner) {
      if (W.Address % Width || W.Owner->Size % Width)
        return failure("misaligned deferred_work container or member");
    } else {
      auto Work = resolve(Image, Layout, W.Symbol, Width);
      if (!Work)
        return Work.takeError();
      if (Work->Size < 4 * Width)
        return failure("work_struct requires four guest words");
      W.Address = Work->Address;
      W.Size = Work->Size;
    }
    auto Overlap = [&](uint64_t A, uint64_t Size) {
      return A < W.Address + W.Size && W.Address < A + Size;
    };
    if ((Module && Overlap(Module->Address, Module->Size)) ||
        Drivers.overlaps(W.Address, W.Size))
      return failure("deferred work overlaps a module or driver object");
    for (const auto &Other : llvm::ArrayRef(Items).take_front(I))
      if (Overlap(Other.Address, Other.Size))
        return failure("overlapping deferred work objects");
    auto A = resolveFunction(Image, Layout, W.Function, "deferred work");
    if (!A)
      return A.takeError();
    W.Callback = *A;
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::registrationError(llvm::StringRef Name,
                                             const llvm::Twine &Detail) const {
  return failure(Detail + " while handling " + Name +
                 " at driver_registrations[" + llvm::Twine(Next) + "]");
}

llvm::Error KernelDrivers::finishCall(KernelServices &Services,
                                      ExecutionBackend &CPU,
                                      const IntegerABI &ABI) {
  if (!PendingCall)
    return failure("no pending kernel driver callback");
  if (PendingCall->Action == DriverCall::NetSetup) {
    if (auto E = finishNetDevice(Services, CPU, ABI, *PendingCall))
      return E;
    PendingCall.reset();
    return llvm::Error::success();
  }

  if (PendingCall->perNet()) {
    if (auto E = finishPerNet(Services, CPU, ABI, *PendingCall))
      return E;
    PendingCall.reset();
    return llvm::Error::success();
  }

  if (PendingCall->Action == DriverCall::ClassRelease) {
    if (Services.Heap.Live.count(PendingCall->Argument))
      return failure("heap_class release callback did not free its class");
    Records[PendingCall->Index].Released = ++Releases;
    PendingCall.reset();
    return llvm::Error::success();
  }
  auto E = PendingCall->Action == DriverCall::IDSetup
               ? finishIDSetup(Services, CPU, ABI)
               : finishHotplug(CPU, ABI, *PendingCall);
  if (E)
    return E;
  PendingCall.reset();
  return llvm::Error::success();
}

llvm::Error KernelDrivers::Record::TargetFabric::check(KernelServices &Services,
                                                       ExecutionBackend &CPU,
                                                       uint64_t Address,
                                                       uint64_t Owner) const {
  // target_core_fabric_ops begins with module, fabric_alias and fabric_name.
  // The remaining operation table belongs to the module. No callback runs
  // during the observed registration and subsequent release.
  const unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  auto Module = readKernelPointer(CPU, Address, Services.Transferred,
                                  "target fabric module");
  if (!Module)
    return Module.takeError();
  if (*Module != Owner)
    return failure("target_fabric module mismatch");
  auto Match = [&](unsigned Index, llvm::StringRef Expected) -> llvm::Error {
    auto P = readKernelPointer(CPU, Address + Index * W, Services.Transferred,
                               "target fabric name");
    if (!P)
      return P.takeError();
    if (!*P && Expected.empty())
      return llvm::Error::success();
    if (!*P || Expected.empty())
      return failure("target_fabric name or alias pointer mismatch");
    auto Actual = Services.string(CPU, *P, 32);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != Expected)
      return failure("target_fabric name or alias mismatch");
    return llvm::Error::success();
  };
  if (auto E = Match(1, Alias))
    return E;
  return Match(2, Name);
}

llvm::Error KernelDrivers::Record::DeviceDriver::check(KernelServices &Services,
                                                       ExecutionBackend &CPU,
                                                       uint64_t Address,
                                                       uint64_t Owner) const {
  // The ordinary device_driver prefix consists of name, bus and owner.
  // Do not follow driver-private data or invoke a probe.
  unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  auto P = readKernelPointer(CPU, Address, Services.Transferred,
                             "device_driver.name");
  if (!P)
    return P.takeError();
  auto S = Services.string(CPU, *P, Name.size() + 1);
  if (!S)
    return S.takeError();
  if (*S != Name)
    return failure("device_driver name mismatch");
  auto B = readKernelPointer(CPU, Address + W, Services.Transferred,
                             "device_driver.bus");
  if (!B)
    return B.takeError();
  if (*B != BusAddress)
    return failure("device_driver bus mismatch");
  auto M = readKernelPointer(CPU, Address + 2 * W, Services.Transferred,
                             "device_driver.owner");
  if (!M)
    return M.takeError();
  if (*M != Owner)
    return failure("device_driver module owner mismatch");
  return llvm::Error::success();
}

llvm::Expected<bool> KernelDrivers::handle(KernelServices &Services,
                                           ExecutionBackend &CPU,
                                           const IntegerABI &ABI,
                                           llvm::StringRef Name,
                                           llvm::ArrayRef<uint64_t> Args) {
  if (PendingCall && PendingCall->Action == DriverCall::NetSetup)
    return setupNetDevice(Services, CPU, ABI, Name, Args);

  if (PendingCall && PendingCall->Action == DriverCall::ClassRelease) {
    if (Name != "kfree" || Args[0] != PendingCall->Argument)
      return false;
    if (auto E = Services.Heap.release(CPU, Args[0], 0, Services.Transferred,
                                       {}, KernelHeap::Allocator::DeviceClass))
      return std::move(E);
    return true;
  }
  // An empty initial network namespace can be traversed by the module
  // under RTNL during its exit callback. Keep the lock scoped to it.
  if (PendingCall && PendingCall->Action == DriverCall::NetExit &&
      (Name == "rtnl_lock" || Name == "rtnl_unlock")) {
    if (!Services.DriverPolicy || !Services.DriverPolicy->NoNetworkDevices)
      return failure("pernet RTNL requires driver_policy.network_devices=none");
    auto &P = std::get<PerNet>(Records[PendingCall->Index].Resource);
    const bool Lock = Name == "rtnl_lock";
    if (P.RtnlLocked == Lock)
      return failure("unbalanced pernet RTNL lock");
    P.RtnlLocked = Lock;
    if (!Lock)
      ++P.RtnlPairs;
    return true;
  }
  // Allow the declared namespace proc entries. Other registration
  // helpers must not consume the next observation during a callback.
  if (PendingCall && PendingCall->perNet() &&
      (Name == "_proc_mkdir" || Name == "proc_create_net_single" ||
       Name == "remove_proc_entry") &&
      std::get<PerNet>(Records[PendingCall->Index].Resource).ProcNet)
    return handleDirectory(Services, CPU, ABI, Name, Args);
  if (PendingCall &&
      (PendingCall->Action == DriverCall::IDSetup || PendingCall->perNet()))
    return false;
  if (usbHelper(Name)) {
    auto Handled = handleUSB(Services, CPU, ABI, Name, Args);
    if (!Handled || *Handled)
      return Handled;
  }
  if (Name == "driver_for_each_device") {
    // With no bound devices, only a walk from the beginning is possible.
    // The opaque context is never dereferenced and the callback cannot run.
    if (Args[1])
      return failure("driver_for_each_device requires a null start");
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Fn = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Fn)
      return Fn.takeError();
    for (size_t I = 0; I < Next; ++I) {
      auto &R = Records[I];
      if (!R.Walk || !R.active() || Args[0] != R.Address + R.Walk->Offset)
        continue;
      if (*Fn != R.Walk->Function)
        return failure("driver_for_each_device callback mismatch");
      if (auto E = CPU.writeRegister(ABI.info().Result, {0, 0}))
        return std::move(E);
      ++R.Walk->Calls;
      return true;
    }
    return failure("driver_for_each_device requires an active device_walk");
  }

  if (Name == "sysfs_bin_attr_simple_read")
    return readBinaryAttribute(Services, CPU, ABI, Args);
  const bool Keyed = Name == "__class_register";
  const auto *API = llvm::find_if(Registrations, [&](const auto &A) {
    return A.matches(Name) || (Keyed && A.Kind == "class");
  });
  if (API == std::end(Registrations))
    return handleResource(Services, CPU, ABI, Name, Args);
  if (Name == API->Unregister) {
    // The simple wrapper accepts a null output after a failed registration.
    if (API->Kind == "led_trigger_simple" && !Args[0])
      return true;
    // SPI and serdev share driver_unregister. Match the release import
    // for the actual active record, including any embedded object offset.
    for (size_t I = 0; I != Next; ++I) {
      auto &R = Records[I];
      if (R.namedResource() || !R.active())
        continue;
      const auto *Registered = registrationAPI(R.Kind);
      if (Registered->Unregister != Name)
        continue;
      // iSCSI unregisters its original template. Other SCSI transports
      // release the handle returned at registration.
      const auto Target = R.Trigger ? R.Trigger->Handle
                          : R.Transport && R.Kind != "iscsi_transport"
                              ? *R.Transport
                              : R.Address + R.DriverOffset;
      // sock_unregister takes the family number, not the registered table.
      const bool Match =
          R.Kind == "sock_family"
              ? static_cast<uint32_t>(Args[0]) == R.Selector->Number
              : Args[Registered->hasParent() ? 1 : 0] == Target;
      if (Match) {
        if (R.Fabric)
          if (auto E = R.Fabric->check(Services, CPU, R.Address, Owner))
            return std::move(E);
        if (R.File)
          if (auto E = R.File->check(Services, CPU, Args[0], R.Address, R.Size))
            return std::move(E);
        if (R.Device)
          if (auto E =
                  R.Device->check(Services, CPU, Target, R.RegistrationOwner))
            return std::move(E);
        if (R.Kind == "bus_type")
          for (const auto &Child : llvm::ArrayRef(Records).take_front(Next))
            if (Child.active() && Child.Device &&
                Child.Device->BusAddress == R.Address)
              return failure(
                  "bus_unregister still has an active device_driver");

        if (R.Kind == "class" && hasActiveDevice(R))
          return failure("class_unregister still has an active device");
        if (auto &C = R.DynamicClass) {
          if (PendingCall)
            return failure("nested heap_class release");
          if (auto E = C->check(Services, CPU, R.Address, R.Symbol, true))
            return std::move(E);
          PendingCall =
              DriverCall{DriverCall::ClassRelease, C->Release, R.Address, I};
          return true;
        }
        if (R.Kind == "pci")
          for (const auto &Child : llvm::ArrayRef(Records).take_front(Next))
            if (Child.active() && Child.File && Child.File->Parent == R.Address)
              return failure("PCI driver still has an active driver_file");
        if (R.Attribute)
          if (auto E = R.Attribute->check(Services, CPU, Args[0], R.Address,
                                          R.Size, true))
            return std::move(E);
        if (R.Serial)
          if (auto E = R.Serial->update(Services, CPU, R.Address, Owner, true))
            return std::move(E);
        if (R.Family)
          if (auto E = R.Family->check(Services, CPU, R.Address,
                                       R.RegistrationOwner, true))
            return std::move(E);
        if (R.Selector)
          if (auto E = R.checkProtocol(Services, CPU, Owner))
            return std::move(E);
        if (R.Notifier)
          if (auto E = R.Notifier->check(Services, CPU, Args[0], R.Address))
            return std::move(E);
        if (Name == "bus_unregister")
          for (const auto &P : llvm::ArrayRef(Records).take_front(Next))
            if (const auto *C = std::get_if<USBChild>(&P.Resource);
                C && C->BusAddress == R.Address && P.active())
              return failure("bus still has a registered USB serial driver");
        if (Name == "unregister_filesystem" ||
            Name == "textsearch_unregister" ||
            Name == "unregister_acpi_bus_type" || R.Notifier || R.Family)
          if (auto E = CPU.writeRegister(ABI.info().Result, {0, 0}))
            return std::move(E);
        R.Released = ++Releases;
        return true;
      }
    }
    // driver_unregister warns and returns when drv->p is absent. Only
    // accept the explicitly observed warning for this failed registration.
    // A duplicate release must never fall through to an older failure.
    if (Name == "pci_unregister_driver" ||
        Name == "platform_driver_unregister") {
      for (size_t I = Next; I > 0; --I) {
        auto &R = Records[I - 1];
        if (R.Kind != API->Kind || R.Address != Args[0])
          continue;
        if (!R.WarnAfterError || R.UnregisterWarned)
          break;
        R.UnregisterWarned = true;
        return true;
      }
    }

    return failure("no matching active driver for " + Name);
  }
  if (Next == Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  auto &R = Records[Next];
  unsigned DriverArg = API->Order == OwnerDriver || API->hasParent() ||
                               API->Kind == "led_trigger_simple"
                           ? 1
                           : 0;
  unsigned OwnerArg = API->Order == DriverNameOwner ? 2 : 1 - DriverArg;
  const bool EmbeddedOwner = Name == API->embeddedOwnerImport();
  if (R.Kind != API->Kind)
    return registrationError(
        Name, "driver registration bus, object or owner mismatch (expected " +
                  llvm::Twine(R.Kind.empty() ? "resource" : R.Kind) +
                  ", observed " + API->Kind + ")");
  if (auto &C = R.DynamicClass) {
    if (Keyed != C->legacy())
      return registrationError(Name, "heap_class registration ABI mismatch");
    if (auto E = C->check(Services, CPU, Args[DriverArg], R.Symbol, false))
      return std::move(E);
    R.Address = Args[DriverArg];
  }
  const uint64_t ExpectedObject = R.Address + (R.Device ? R.DriverOffset : 0);
  if (Args[DriverArg] != ExpectedObject)
    return registrationError(
        Name, "driver registration bus, object or owner mismatch (expected " +
                  R.Symbol + " at 0x" + llvm::utohexstr(ExpectedObject) +
                  ", observed object at 0x" + llvm::utohexstr(Args[DriverArg]) +
                  ")");
  if (const auto &D = R.Device) {
    bool BusActive = false;
    for (const auto &Prior : llvm::ArrayRef(Records).take_front(Next)) {
      if (!Prior.active())
        continue;
      if (Prior.Kind == "bus_type" && Prior.Address == D->BusAddress)
        BusActive = true;
      if (Prior.Device && Prior.Device->BusAddress == D->BusAddress &&
          Prior.Device->Name == D->Name)
        return failure("duplicate active device_driver on the same bus");
    }
    if (!BusActive)
      return failure("device_driver requires an active bus_type");
    if (auto E = D->check(Services, CPU, ExpectedObject, R.RegistrationOwner))
      return std::move(E);
  }
  if (EmbeddedOwner != bool(R.OwnerOffset))
    return registrationError(
        Name, EmbeddedOwner
                  ? "driver owner mismatch (missing owner_offset)"
                  : "driver owner mismatch (unexpected owner_offset)");
  if (!EmbeddedOwner && API->Order != ObjectOnly &&
      Args[OwnerArg] != R.RegistrationOwner)
    return registrationError(
        Name,
        "driver registration bus, object or owner mismatch (wrong owner) for " +
            R.Symbol);
  // Before class_register(const struct class *), the lock class key was
  // passed explicitly. Its type can be empty without lockdep. Record its
  // identity without reading storage or simulating the lock dependency graph.
  if (Keyed && (!Args[1] || Args[1] >= uint64_t(-4095)))
    return registrationError(Name,
                             "__class_register requires a lock class key");
  if (R.Kind == "proto" &&
      static_cast<uint32_t>(Args[1]) != R.Selector->AllocateSlab)
    return registrationError(Name, "socket protocol alloc_slab mismatch");
  if (R.Features && R.Features != static_cast<uint32_t>(Args[1]))
    return registrationError(Name, "vsock transport features mismatch");
  for (const auto &Previous : llvm::ArrayRef(Records).take_front(Next)) {
    if (!Previous.active())
      continue;
    if (R.Notifier && Previous.Notifier && R.Kind == Previous.Kind &&
        R.Notifier->BusAddress == Previous.Notifier->BusAddress)
      return failure(R.Kind + " already has an active notifier");
    if (!R.Error && R.DynamicClass && Previous.DynamicClass &&
        Previous.Symbol == R.Symbol)
      return failure("duplicate active heap_class name");
    if (!R.Error && R.Fabric && Previous.Fabric &&
        (R.Fabric->Name == Previous.Fabric->Name ||
         (!R.Fabric->Alias.empty() &&
          R.Fabric->Alias == Previous.Fabric->Alias)))
      return failure("duplicate active target_fabric name or alias");
    if (R.Trigger && R.Trigger->Handle && Previous.Trigger &&
        R.Trigger->Name == Previous.Trigger->Name)
      return failure("LED trigger name already registered");
    if (!R.Error && R.Serial && Previous.Serial &&
        R.Serial->overlaps(*Previous.Serial))
      return failure("uart_driver names or minor ranges already in use");
    if (!R.Error && R.Family && Previous.Family &&
        R.Family->overlaps(*Previous.Family))
      return failure("active generic netlink families overlap");
    if (!R.Error && R.Selector && R.Kind != "packet_type" &&
        Previous.Kind == R.Kind &&
        Previous.Selector->Number == R.Selector->Number &&
        Previous.Selector->Name == R.Selector->Name)
      return failure("protocol selector already in use");
    if (!R.Error && (Previous.Features & R.Features))
      return failure("vsock transport feature already in use");
    if (Previous.overlaps(R.Address, R.Size) ||
        (R.Selector && R.Selector->CAN &&
         (Previous.overlaps(R.Selector->CAN->Address, R.Selector->CAN->Size) ||
          Previous.overlaps(R.Selector->CAN->OpsAddress,
                            R.Selector->CAN->OpsSize))))
      return failure("overlapping active driver registration");
  }
  const bool ReadOnly =
      (API->Kind == "class" && !Keyed) || API->Kind == "bus_type" ||
      R.Features || API->Kind == "rate_control" || API->Kind == "sock_diag" ||
      API->Kind == "sock_family" || API->Kind == "can_proto" || R.File ||
      R.Attribute || (API->Kind == "lowpan_nhc" && !R.Selector->Function) ||
      R.Fabric || API->createsTransport();
  auto Accessible =
      CPU.canAccess(R.Address, R.Size, ReadOnly ? Read : Read | Write);
  if (!Accessible)
    return Accessible.takeError();
  if (!*Accessible)
    return failure(
        ReadOnly
            ? API->Kind + " registration requires readable guest data"
            : llvm::Twine("driver registration requires writable guest data"));
  if (R.Fabric)
    if (auto E = R.Fabric->check(Services, CPU, R.Address, Owner))
      return std::move(E);
  if (R.Family)
    if (auto E = R.Family->check(Services, CPU, R.Address, R.RegistrationOwner,
                                 false))
      return std::move(E);
  if (R.Selector) {
    if (auto E = R.checkProtocol(Services, CPU, Owner))
      return std::move(E);
    // The old helper runs idsetup before checking for duplicate entries.
    if (R.Kind == "lowpan_nhc" && R.Selector->Function) {
      if (PendingCall)
        return failure("nested kernel driver callback");
      PendingCall = DriverCall{DriverCall::IDSetup, R.Selector->Function,
                               R.Address, Next};
      return true;
    }
  }
  if (R.File) {
    const auto &A = *R.File;
    bool Active = false;
    for (const auto &P : llvm::ArrayRef(Records).take_front(Next)) {
      if (!P.active())
        continue;
      if (P.Kind == "pci" && P.Address == A.Parent && P.Symbol == A.PCI)
        Active = true;
      if (P.File && P.File->Parent == A.Parent) {
        if (P.File->Offset != A.Offset)
          return failure("conflicting PCI device_driver_offset");
        if (!R.Error && P.File->Name == A.Name)
          return failure("driver_file name already registered");
      }
    }
    if (!Active)
      return failure("driver_file requires an active PCI driver");
    if (auto E = A.check(Services, CPU, Args[0], R.Address, R.Size))
      return std::move(E);
  }
  if (R.Attribute) {
    auto &A = *R.Attribute;
    if (auto E = checkHandle(Args[0], "sysfs parent"))
      return std::move(E);
    for (const auto &P : llvm::ArrayRef(Records).take_front(Next))
      if (!R.Error && P.active() && P.Attribute &&
          P.Attribute->Parent == Args[0] && P.Attribute->Name == A.Name)
        return failure("sysfs binary attribute already registered");
    if (auto E = A.check(Services, CPU, Args[0], R.Address, R.Size, false))
      return std::move(E);
  }
  if (R.Notifier)
    if (auto E = R.Notifier->check(Services, CPU, Args[0], R.Address))
      return std::move(E);
  if (EmbeddedOwner) {
    auto Value = readKernelPointer(CPU, R.Address + R.OwnerOffset,
                                   Services.Transferred, "driver module owner");
    if (!Value)
      return Value.takeError();
    if (*Value != (R.NullOwner ? 0 : R.RegistrationOwner))
      return registrationError(Name, "embedded driver owner mismatch");
  }
  if (API->hasModuleName()) {
    unsigned NameArg = API->Order == DriverNameOwner ? 1 : 2;
    auto Module = Services.string(CPU, Args[NameArg], R.ModuleName.size() + 1);
    if (!Module)
      return Module.takeError();
    if (*Module != R.ModuleName)
      return registrationError(Name,
                               "driver registration module name mismatch");
  }
  if (const auto &T = R.Trigger) {
    auto NameValue = Services.string(CPU, Args[0], T->Name.size() + 1);
    if (!NameValue)
      return NameValue.takeError();
    if (*NameValue != T->Name)
      return registrationError(Name, "LED trigger name mismatch");
    if (T->Handle)
      if (auto E = checkUnmapped(CPU, T->Handle, "LED trigger"))
        return std::move(E);
    // Both outcomes write *tp. Unregister takes the value, not the slot.
    uint8_t Bytes[8];
    llvm::support::endian::write64le(Bytes, T->Handle);
    if (auto E = Services.store(CPU, R.Address,
                                llvm::ArrayRef<uint8_t>(Bytes, R.Size)))
      return std::move(E);
  }
  if (R.Transport)
    if (auto E = checkUnmapped(CPU, *R.Transport, "SCSI transport"))
      return std::move(E);
  if (R.Serial)
    if (auto E = R.Serial->update(Services, CPU, R.Address, Owner, false))
      return std::move(E);
  if (R.Family && !R.Error)
    if (auto E = R.Family->publish(Services, CPU, R.Address))
      return std::move(E);
  // Void registration helpers leave the result register alone.
  if (!API->returnsVoid()) {
    const auto Result = R.Transport.value_or(uint64_t(0) - R.Error);
    if (auto E = CPU.writeRegister(ABI.info().Result,
                                   {Result & ABI.info().wordMax(), 0}))
      return std::move(E);
  }
  if (R.DynamicClass && !R.Error)
    Services.Heap.Live.at(R.Address).Source =
        KernelHeap::Allocator::DeviceClass;
  if (Keyed)
    R.LockKey = Args[1];
  ++Next;
  return true;
}

j::Object KernelDrivers::report() const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  j::Array List;
  size_t Active = 0;
  for (size_t I = 0; I != Records.size(); ++I) {
    const auto &R = Records[I];
    // A namespace initializer may already be registering its directory.
    // It becomes active only after the guest callback returns success.
    const bool Pending =
        I >= Next ||
        (PendingCall && PendingCall->Action == DriverCall::NetInit &&
         PendingCall->Index == I);
    const char *Status = Pending      ? "pending"
                         : R.failed() ? "failed"
                         : R.Released ? "released"
                                      : "active";
    Active += !Pending && R.active();
    j::Object O{{"status", Status}};
    if (!R.Dependency.empty()) {
      O["dependency_id"] = R.Dependency;
      O["owner"] = Hex(R.RegistrationOwner);
    }
    if (R.Device) {
      O["bus_symbol"] = R.Device->Bus;
      O["bus_address"] = Hex(R.Device->BusAddress);
      O["name"] = R.Device->Name;
      O["driver_address"] = Hex(R.Address + R.DriverOffset);
    }

    if (R.namedResource())
      R.reportResource(O);
    else {
      O["address"] = Hex(R.Address);
      if (R.Transport)
        O["transport"] = Hex(*R.Transport);
      else if (!registrationAPI(R.Kind)->returnsVoid())
        O["errno"] = R.Error;
      if (registrationAPI(R.Kind)->Order == ObjectOnly) {
        if (const auto &C = R.DynamicClass) {
          O["heap_class"] = R.Symbol;
          O["class_size"] = C->Bytes;
          O["class_release"] = C->ClassRelease;
          O["class_release_address"] = Hex(C->Release);
          if (C->DevFunction) {
            O["dev_release"] = C->DevRelease;
            O["dev_release_address"] = Hex(C->DevFunction);
          }
        } else
          O[R.Kind] = R.Symbol;
        if (R.Fabric) {
          O["name"] = R.Fabric->Name;
          if (!R.Fabric->Alias.empty())
            O["alias"] = R.Fabric->Alias;
        }
        if (R.Trigger) {
          O["name"] = R.Trigger->Name;
          O["trigger"] = Hex(R.Trigger->Handle);
        }
        if (R.Serial)
          R.Serial->report(O);
        if (R.Family)
          R.Family->report(O);
        if (R.Selector)
          R.Selector->report(O, R.Kind, registrationAPI(R.Kind)->Selector,
                             I < Next);
        if (R.File) {
          const auto &A = *R.File;
          O["pci_driver"] = A.PCI;
          O["device_driver_offset"] = A.Offset;
          O["parent"] = Hex(A.Parent + A.Offset);
          O["name"] = A.Name;
          O["mode"] = A.Mode;
          if (A.ShowFunction) {
            O["show"] = A.Show;
            O["show_address"] = Hex(A.ShowFunction);
          }
          if (A.StoreFunction) {
            O["store"] = A.Store;
            O["store_address"] = Hex(A.StoreFunction);
          }
        }
        if (R.Attribute) {
          const auto &A = *R.Attribute;
          O["parent_symbol"] = A.ParentSymbol;
          O["name"] = A.Name;
          O["read"] = A.ReadCallback;
          O["read_address"] = Hex(A.Function);
          if (I < Next) {
            O["parent"] = Hex(A.Parent);
            O["size"] = Hex(A.Bytes);
            O["mode"] = 0444;
            if (A.Data)
              O["data"] = Hex(A.Data);
          }
        }
        if (R.Notifier) {
          if (!R.Notifier->Bus.empty()) {
            O["bus_symbol"] = R.Notifier->Bus;
            O["bus_address"] = Hex(R.Notifier->BusAddress);
          }
          O["callback"] = R.Notifier->Callback;
          O["callback_address"] = Hex(R.Notifier->Function);
        }
        if (R.LockKey)
          O["lock_class_key"] = Hex(R.LockKey);
        if (R.Features)
          O["features"] = R.Features;
      } else {
        O["bus"] = R.Kind;
        O["driver"] = R.Symbol;
      }
    }
    if (R.WarnAfterError) {
      O["unregister_after_error"] = "warn";
      O["unregister_warned"] = R.UnregisterWarned;
    }
    if (auto &W = R.Walk)
      O["device_walk"] = j::Object{{"devices", "none"},
                                   {"callback", W->Callback},
                                   {"device_driver_offset", Hex(W->Offset)},
                                   {"callback_address", Hex(W->Function)},
                                   {"calls", Hex(W->Calls)}};

    if (R.Released)
      O["release_order"] = R.Released;
    if (R.OwnerOffset)
      O["owner_offset"] = Hex(R.OwnerOffset);
    if (R.NullOwner)
      O["owner_is_null"] = true;
    if (R.DriverOffset)
      O["driver_offset"] = Hex(R.DriverOffset);
    if (!R.ModuleName.empty())
      O["module_name"] = R.ModuleName;
    List.push_back(std::move(O));
  }
  return j::Object{{"owner", Hex(Owner)},
                   {"consumed", Hex(Next)},
                   {"active", Hex(Active)},
                   {"records", std::move(List)}};
}
} // namespace neverd::emulation::linux_supervisor
