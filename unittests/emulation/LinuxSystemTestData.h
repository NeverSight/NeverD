//===- LinuxSystemTestData.h - Scripted LP64 guest observations ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TEST_LINUXSYSTEMTESTDATA_H
#define NEVERD_TEST_LINUXSYSTEMTESTDATA_H

#include "llvm/ADT/StringRef.h"

namespace neverd::emulation {
// Counts deliberately differ from the task mask. IDs straddle both byte
// and word boundaries, with a separately supplied NUMA node.
inline constexpr llvm::StringLiteral SystemObservations = R"({"linux_kernel":{
  "tasks":[{"id":2000,"group_leader":true}],
  "cpu":{"current":70,"node":5,"nr_cpu_ids":72,"mask_bytes":16,
         "configured":72,"online":19,"affinity":[0,1,7,8,31,63,64,70]},
  "sysinfo":{"uptime":4294967315,"loads":[65535,4294967424,"18446744073709551615"],
             "totalram":1048867,"freeram":144470,"sharedram":321,"bufferram":1313,
             "totalswap":4660,"freeswap":290,"procs":65530,"totalhigh":79225,
             "freehigh":9029,"mem_unit":4096}
}})";

// The active cpuset is a strict superset of the initial task mask and
// deliberately lists CPUs out of order.
inline constexpr llvm::StringLiteral AffinityObservations = R"({"linux_kernel":{
  "tasks":[{"id":2000,"group_leader":true}],
  "cpu":{"current":70,"node":5,"nr_cpu_ids":72,"mask_bytes":16,
         "configured":72,"online":19,"affinity":[1,70],
         "allowed_cpus":[{"cpu":7,"node":2},{"cpu":64,"node":4},
                         {"cpu":1,"node":0},{"cpu":71,"node":6},
                         {"cpu":8,"node":3},{"cpu":70,"node":5}]}
}})";

inline constexpr llvm::StringLiteral RseqObservations = R"({"linux_kernel":{
  "cpu":{"current":70,"node":5,"nr_cpu_ids":72,"mask_bytes":16,
         "configured":72,"online":19,"affinity":[7,70],
         "allowed_cpus":[{"cpu":7,"node":2},{"cpu":70,"node":5}]},
  "rseq":{"abi":"extended","clear_on_register":true,
          "mm_cids":[{"cpu":7,"mm_cid":3},{"cpu":70,"mm_cid":1}]}
}})";

// Non-integral time units, counters wider than 32 bits and observed
// policies for the local leader and two foreign task IDs.
inline constexpr llvm::StringLiteral TaskObservations = R"({
  "linux_priority":{"tasks":[{"id":1000,"nice":-3}]},
  "linux_kernel":{
    "tasks":[{"id":2000,"group_leader":true},{"id":2001,"group_leader":false}],
    "resource_usage":{
      "elapsed_ticks":4294967299,
      "self":{"user_ns":2019999999,"system_ns":3000000999,"maxrss_kib":8192,
              "minflt":4294967313,"majflt":3,"inblock":4,"oublock":5,"nvcsw":6,"nivcsw":7},
      "children":{"user_ns":9999999,"system_ns":10000000,"maxrss_kib":64,
                  "minflt":1,"majflt":2,"inblock":3,"oublock":4,"nvcsw":5,"nivcsw":6},
      "threads":[{"id":1000,"user_ns":1234567899,"system_ns":1,"maxrss_kib":8192,
                  "minflt":1,"majflt":0,"inblock":1,"oublock":0,"nvcsw":1,"nivcsw":1}]},
    "scheduling":[
      {"id":1000,"policy":0,"priority":0,"reset_on_fork":false,"rr_interval_ns":0,
       "attributes":{"runtime_ns":4000000,"deadline_ns":0,"period_ns":0,
                     "util_min":128,"util_max":768,"deadline_flags":0}},
      {"id":2000,"policy":2,"priority":87,"reset_on_fork":true,"rr_interval_ns":1234567890,
       "attributes":{"runtime_ns":0,"deadline_ns":0,"period_ns":0,
                     "util_min":128,"util_max":1024,"deadline_flags":0}},
      {"id":2001,"policy":6,"priority":0,"reset_on_fork":true,
       "attributes":{"runtime_ns":1000,"deadline_ns":3000,"period_ns":4000,
                     "util_min":0,"util_max":1024,"deadline_flags":6}}]
  }
})";

inline constexpr llvm::StringLiteral GroupObservations = R"({
  "linux_files":{"files":[],"dynamic_proc":{"name":"fixture","parent_pid":12,
    "groups":[7,70001,70001],"process_group_id":42,"session_id":23}}
})";

// Query results and list visibility are deliberately independent.
inline constexpr llvm::StringLiteral XAttrObservations = R"({
  "linux_kernel":{"xattr_query_import":"target-before-name"},
  "linux_files":{"files":[{"path":"/fixture/attrs","bytes_hex":"616263",
    "extended_attributes":{
      "queries":[{"name":"user.kind","bytes_hex":"4100ff"},
                 {"name":"user.empty","bytes_hex":""},
                 {"name":"user.missing","errno":61}],
      "list":["user.kind","user.hidden"]}}]}
})";
} // namespace neverd::emulation
#endif // NEVERD_TEST_LINUXSYSTEMTESTDATA_H
