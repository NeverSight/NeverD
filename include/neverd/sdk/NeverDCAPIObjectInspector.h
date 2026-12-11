//===- NeverDCAPIObjectInspector.h - Artifact inspection C API -----*- C
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Versioned offline artifact queries without a decompilation session.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_NEVERDCAPIOBJECTINSPECTOR_H
#define NEVERD_SDK_NEVERDCAPIOBJECTINSPECTOR_H

#include "neverd/sdk/NeverDCAPISession.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Query a UTF-8 local path. Request is a v1 JSON object, or NULL for a
/// summary. A NULL Path is valid for the capabilities query. The borrowed
/// probe is used only during this call. Free the owned report (including
/// cancelled and error reports) with neverd_free_string.
NEVERD_API const char *
neverd_object_inspector_json_v1(const char *Path, const char *Request,
                                neverd_cancel_probe_fn Stop, void *Context);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_NEVERDCAPIOBJECTINSPECTOR_H
