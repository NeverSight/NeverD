# Offline Web and desktop artifacts

Work only on an authorized local capture. Do not launch a browser or app,
run package scripts, fetch URLs, follow external references or extract files.
Prefer a single file; a directory inventory can include unrelated material.

## Check the reader and the result

```sh
neverd web capabilities
neverd web inspect "./captured-app"
```

1. Check `capabilities` first. On `capability_unavailable` stop. Look in
   `analysis[]` by `kind`; check `available` where present, supported profiles
   and limits. For JS parsing require `javascript_syntax_inventory`; HTML
   inventory (`html_script_candidates`) can exist without it.
   `operations` names backend operations, **not** CLI spellings.
   `web --help` can omit positional forms such as `html`. Bare `neverd web`
   prints additional usage to stderr and exits 2; it is not a capability test.
2. `inspect` inventories the supplied root. For a single file the artifact
   index is 0. Directory entries also occupy positions. Use the same unchanged
   root and count from each page's `offset`, not from the first file you see.
   A hash such as `artifact_id` is not an index. If paths are redacted and
   selection is ambiguous, ask for the specific file or a verified mapping.
3. Do **not** append `--json`. Read stdout as JSON Lines, keep stderr separate
   and check the final exit. Inspect every record's `status`, then the requested
   operation's result. An initial `analysis_status: not_analyzed` only
   inventories the input. Report `partial` with its reason.
   A later `status: error`, nonzero exit or missing result is not success.
   Never turn redacted fields into empty names, source text or zero counts.

## JavaScript and source maps

```sh
neverd web source "./entry.mjs" module
neverd web bindings "./bundle.js" script
neverd web modules "./entry.cjs" commonjs
neverd web bundles "./bundle.js" script
neverd web view "./bundle.js" script
neverd web map "./bundle.js.map"
```

| Requested evidence | How to read it |
| --- | --- |
| Syntax | Choose `script`, `module` or `commonjs` from producer or tag evidence. Check `parse_status` and `diagnostics`. Even `status: ok` can accompany `invalid_syntax`. |
| Scope or imports | `bindings` gives lexical evidence, `modules` static module references, `semantics` selected primitive values and effects. A reference is not evidence of a runtime load. |
| webpack or readable structure | Check `bundle_status` and `module_count`. `not_detected` means no supported partition was identified. `view` is a structural projection, not the original unminified program. `anchor` uses byte offset and length. |
| Source Map v3 | Check `format_status`, `association_status`, `mapping_coverage` and each source's `content_status`. With `unbound`, do not attribute a map to a similarly named bundle. With `not_supplied`, original text is absent. Generated and original `line` / `utf16_column` coordinates are not byte offsets. |

For `modules` and `html-modules`, read the `requests` and `imports` pages
separately. `import "./colors.mjs"` contributes one `esm_import` request but
no local binding: `request_count: 1` and `import_count: 0` can both be right.
Do not add repeated summary counts across pages. Check `link_status` and
`runtime_target_verified` before describing what a request refers to.

## HTML: select the script, not just the file

```sh
neverd web html "./index.html" 0
neverd web html-source "./index.html" 0 1
neverd web html-modules "./index.html" 0 1
```

Read only pages with `record_kind: scripts` to compute the **script index**:
page `offset` plus zero-based position in `items`. Count external tags and
non-JavaScript data blocks in the inventory too.
Do not use `script_id`, a byte offset, or a position among inline scripts only.

Here artifact 0 has an external tag at index 0 and an inline module at 1.
Confirm `has_src: false`, `body_status: raw_inline_source_candidate`, a
`candidate_artifact_id` and `source_type` before asking for source structure
or module evidence.
If the request is for an external tag, report `external_script_body_ignored`;
ask for the captured file instead. `html_source_unavailable` can appear on
stderr with exit 1 even when **all** JSON records say `ok`. Do not infer
browser execution, import-map activation or actual network requests.

## npm packages and archives

```sh
neverd web packages "./package.json" package-json
neverd web packages "./package-lock.json" npm-lock
```

Use the matching `node_package_metadata` input kind. A manifest declares
dependencies; a supported npm lockfile (v1–3) records resolution evidence.
Neither establishes what was installed or executed.

For an archive require `kind: package_archive`, `available: true` and the
matching `formats` entry (`tar`, `tgz` or `zip`). Also check `gzip_available`
for TGZ or `zip_deflate_available` for deflated ZIP. Compression support
alone is insufficient. On `package_archive_path_policy_unavailable` stop at
the outer inventory; no member analysis succeeded.

```sh
neverd web archive "./package.tgz" tgz
neverd web archive-packages "./package.tgz" tgz 0 0 package-json
```

The two numbers are **artifact index, member index**. Read `member_index`,
`kind` and `availability` from the archive inventory. Use the second example
only if independent evidence identifies member 0 as the manifest. If
`path_redacted` is true, a known local digest can help match `blob_sha256`;
do not try successive members until one parses.

## Electron and ASAR

```sh
neverd web electron-manifest "./package.json"
neverd web asar "./app.asar"
neverd web asar-source "./app.asar" 0 - 0 module
```

A manifest gives entry candidates, not proof of activation. For ASAR find
`kind: asar_extraction` and require `available: true`. The example assumes
archive 0, **no unpacked directory** (`-`), an available packed member 0
and known module syntax. For a supplied unpacked subtree use its directory
index from the same root. Never auto-include adjacent files.
`integrity_status` concerns declared bytes, not publisher identity.

## Other producers

Use only a matching advertised `profile` or member of `profiles` for the
known producer, container and architecture. If absent, report the gap.
Brackets below indicate optional arguments, not literal characters.

| Evidence | Positional form after `neverd web` | Selection boundary |
| --- | --- | --- |
| NW.js, VSIX, CEF, WebView | `desktop-manifest ROOT KIND [ARTIFACT_INDEX]` | Choose `nwjs`, `vsix`, `cef-assets` or `webview-assets` for the matching manifest or assets. |
| Chromium or WebView2 DataPack | `pak ROOT PROFILE [ARTIFACT_INDEX]` | Use `datapack_extraction`; a resource index is not a resource ID. |
| Bun | `bun FILE`, then `bun-map FILE MODULE_INDEX` for an available map | See `bun_standalone_extraction`. A module index is not a file offset. |
| Node SEA, nexe, pkg, Wails | `sea ROOT PROFILE [ARTIFACT_INDEX]` or replace `sea` with `nexe`, `pkg` or `wails` | Check `node_sea_extraction`, `nexe_extraction`, `pkg_extraction` or `wails_extraction` respectively. |
| Tauri | `tauri ROOT PROFILE INITIALIZER_ADDRESS [ARTIFACT_INDEX]` | Requires `tauri_extraction` and a known initializer address from the matching build. Never guess it. |

For example, only for a confirmed Node 22.15.0 little-endian 64-bit SEA
**preparation blob**, not a native executable:

```sh
neverd web sea "./sea.blob" node-sea-22.15.0-blob-le64-v1
```

Report the profile, indexes and actual stored evidence. JavaScript bytes,
V8 caches, embedded assets and native code are distinct. Do not substitute an
export, rewrite or live session when a reader refuses.

## Interpret existing offline reports

Separate source candidates from observations in captured HAR or stream
reports. A correlation is not a replay or proof that a particular script
caused a request. Preserve redaction and coverage limits. Do not expose
cookies, tokens or raw payloads, or import a capture merely to read a report.
