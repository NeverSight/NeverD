//===- LinuxPageTestData.h - LP64 guest page workloads -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TEST_LINUXPAGETESTDATA_H
#define NEVERD_TEST_LINUXPAGETESTDATA_H

#include "neverd/emulation/ProcessSession.h"

namespace neverd::emulation {
inline void preparePageWorkload(ProcessOptions &Options, uint32_t Page) {
  auto &Kernel = Options.LinuxKernel.emplace();
  Kernel.PageSize = Page;
  Kernel.ResidencyObservations =
      std::vector<LinuxResidencyObservation>{{0x60000000, {1, 0}}};
  auto &Files = Options.LinuxFiles.emplace();
  Files.DescriptorLimit = 5;
  auto &Mapping =
      Files.Devices["/fixture/pages"].ReadOnlyMappings.emplace_back();
  Mapping.Offset = Page;
  Mapping.Bytes.resize(Page);
  Mapping.Bytes.front() = 0xa1;
  Mapping.Bytes.back() = 0xb2;
}
} // namespace neverd::emulation

#endif // NEVERD_TEST_LINUXPAGETESTDATA_H
