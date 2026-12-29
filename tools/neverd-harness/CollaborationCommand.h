//===- CollaborationCommand.h - Headless peer collaboration ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Attach an explicit peer grant to one run, or drive a headless agent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_COLLABORATIONCOMMAND_H
#define NEVERD_TOOLS_HARNESS_COLLABORATIONCOMMAND_H

class QCommandLineParser;

namespace neverd::harness {
class HarnessController;
int startCollaboration(HarnessController &controller,
                       const QCommandLineParser &parser);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_COLLABORATIONCOMMAND_H
