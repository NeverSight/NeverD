//===- rtl_memory.h - Windows memory exports hidden by macros ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The SDK normally expands these names to CRT calls. The corresponding
/// imports still need the declarations of the exported RTL routines.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SCRIPTS_WINDOWS_TYPES_RTL_MEMORY_H
#define NEVERD_SCRIPTS_WINDOWS_TYPES_RTL_MEMORY_H

#undef RtlCopyMemory
#undef RtlMoveMemory
#undef RtlZeroMemory

// https://learn.microsoft.com/windows-hardware/drivers/ddi/wdm/nf-wdm-rtlcopymemory
// The x86 import libraries provide the move and zero routines, not a
// separate RtlCopyMemory entry.
#ifdef _WIN64
VOID NTAPI RtlCopyMemory(VOID *Destination, const VOID *Source, SIZE_T Length);
#endif
// https://learn.microsoft.com/windows-hardware/drivers/ddi/wdm/nf-wdm-rtlmovememory
VOID NTAPI RtlMoveMemory(VOID *Destination, const VOID *Source, SIZE_T Length);
// https://learn.microsoft.com/windows-hardware/drivers/ddi/wdm/nf-wdm-rtlzeromemory
VOID NTAPI RtlZeroMemory(VOID *Destination, SIZE_T Length);

#endif // NEVERD_SCRIPTS_WINDOWS_TYPES_RTL_MEMORY_H
