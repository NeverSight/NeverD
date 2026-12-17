//===- ARMModes.h - ARM and Thumb modes as an agent reads them --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What an agent is told about the instruction modes of a 32-bit ARM image.
///
/// An image that does not record whether a function is ARM or Thumb code is
/// not decoded there.  The person who loaded it may assert the mode of a
/// function, and the engine then decodes as told.  An agent reads which
/// modes are asserted, since they are that person's word and not the
/// image's, and where a mode is missing it reads who can supply it.
///
/// An agent that has read an entry's bytes may also assume a mode for the
/// session it reads through. The engine decodes the image again with the
/// person's modes and the agent's, and saves neither; the agent's answer
/// names what it assumed, since that is its word, not the image's.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_BINARY_ARMMODES_H
#define NEVERD_TOOLS_COMMON_BINARY_ARMMODES_H

#include "common/transport/Json.h"

#include <functional>

namespace neverd::binary_tools::arm_modes {
using transport::Json;

/// The code of a failure for want of an instruction mode.
inline constexpr char UnknownModeCode[] = "instruction_mode_unknown";

/// The engine's words where no instruction decodes at an address for want
/// of a mode, or because two modes claim it.
inline constexpr char UndecodedModeText[] =
    "unknown or conflicting instruction mode";

/// The tool, and the backend operation, that decode a session's image again
/// with modes an agent assumes.
inline constexpr char AssumeOperation[] = "assume_arm_modes";

/// The function modes the load choice of the metadata payload \p Metadata
/// asserts, as {"0xADDRESS": "arm" | "thumb"}; null where it asserts none.
Json asserted(const Json &Metadata);

/// Rewords the error of the failed worker response \p Response where the
/// engine could not tell ARM from Thumb.  The engine words the remedy for
/// its command line, which an agent does not have.  A failure to decode at
/// an address is the engine's for every architecture with instruction
/// modes, so \p ARMImage is asked whether the image is 32-bit ARM first.
/// A failure that names a function also gives its entry as "function", and
/// \p CanAssume is asked whether the session offers AssumeOperation, which
/// that remedy then names; a failure at a bare address does not.
void rewordUnknownMode(Json &Response, const std::function<bool()> &ARMImage,
                       const std::function<bool()> &CanAssume = {});

/// The function address \p Text names, spelled as load choices key it
/// ("0x" and lowercase digits without leading zeros), or empty when it is
/// no 32-bit address.
std::string entryKey(const std::string &Text);

} // namespace neverd::binary_tools::arm_modes

#endif // NEVERD_TOOLS_COMMON_BINARY_ARMMODES_H
