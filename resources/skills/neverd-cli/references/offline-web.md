# Offline web and desktop artifacts

Use local files from an authorized capture. Never fetch linked resources, run
a package manager, execute scripts, open a browser or launch the application.
Prefer a single file over a parent directory that may include unrelated data.

## Choose the input and parser

```sh
neverd web capabilities
neverd web inspect "./captured-app"
```

The first command describes this build's readers, profiles and limits. The
second inventories the specified file or directory. Use the same root for
follow-up selections and take indexes from that inventory. A directory index,
an archive member index and an inline script index are different coordinates.
Do not reuse indexes after files or the root have changed.

`web` uses positional operations and produces JSON records without a global
`--json` flag. Parse stdout one JSON line at a time; retain stderr and the
exit code. Check `status` on each record. A later refusal can follow a
successful inventory. A recognized container does not imply that its parser
or every compression backend is available.

## JavaScript, HTML and source maps

```sh
neverd web source "./entry.mjs" module
neverd web bindings "./bundle.js" script
neverd web modules "./entry.cjs" commonjs
neverd web map "./bundle.js.map"
neverd web html "./index.html" 0
neverd web html-source "./index.html" 0 0
```

- Choose `script`, `module` or `commonjs` from the producer or script tag.
  `source` describes syntax; `bindings` describes lexical scope; `modules`
  reports static module evidence. A reference does not prove a module loaded.
- `bundles` can identify supported webpack partitions. `view` is a structural
  projection with labels, not executable or original unminified JavaScript.
  `anchor` uses a byte offset and length, not a JavaScript character index.
- The HTML examples assume one local file at artifact 0 with an inline script
  at script index 0. Replace both indexes from the actual records.
  `html-modules` uses the same arguments as `html-source`. Do not infer browser
  activation, resolve external URLs or follow import maps online.
- A Source Map v3 record describes stored mappings. Missing ranges, names or
  source text remain unknown. Check association evidence before attributing a
  map to a generated file. Do not silently substitute a similarly named map.

## Packages and archives

```sh
neverd web packages "./package.json" package-json
neverd web packages "./package-lock.json" npm-lock
```

Before reading an archive, find `kind: package_archive` in the `analysis`
array from `neverd web capabilities`. Require `available: true` and the
requested format in `formats`. Check `gzip_available` for TGZ and
`zip_deflate_available` for deflated ZIP members. A build can list TGZ and
have gzip support but lack the archive path policy. If it reports
`package_archive_path_policy_unavailable`, stop at the outer inventory:
no member analysis succeeded. Do not extract files as a workaround.

```sh
neverd web archive "./package.tgz" tgz
neverd web archive-packages "./package.tgz" tgz 0 0 package-json
```

Use `package-json` for a manifest, `npm-lock` for a supported npm lockfile.
A dependency declaration is not proof of installation. For an archive select
`tar`, `tgz` or `zip` according to the actual container. An inventory does not
require extracting members. Use the last example only if the archive at
artifact 0 reported a package manifest at member 0. Replace those two indexes
independently. Keep declared checksums, measured bytes and publisher claims
separate.

## Desktop and standalone applications

| Evidence | Read-only entry after `neverd web` | Boundary |
| --- | --- | --- |
| Electron package | `electron-manifest FILE` or `asar FILE` | For `asar-source ROOT ARCHIVE_INDEX UNPACKED_INDEX MEMBER_INDEX TYPE` use `-` when no unpacked directory was supplied. Do not assume adjacent files belong to the capture. |
| NW.js, VSIX, CEF or WebView | `desktop-manifest ROOT KIND [ARTIFACT_INDEX]` | Choose `nwjs`, `vsix`, `cef-assets` or `webview-assets` for a matching manifest or asset inventory. |
| Bun | `bun FILE`, then `bun-map FILE MODULE_INDEX` for a listed map | Module indexes are not file offsets. Stored bytes, decoded source and cached code are distinct. |
| Node SEA, nexe, pkg or Wails | `sea ROOT PROFILE [ARTIFACT_INDEX]`; replace `sea` with `nexe`, `pkg` or `wails` for those producers | Require a matching producer profile. Do not infer complete recovery of native code or V8 caches. |
| Tauri | `tauri ROOT PROFILE INITIALIZER_ADDRESS [ARTIFACT_INDEX]` | Requires an initializer address from the matching build. If unavailable, stop at inventory rather than guessing. |

For ASAR, check the separate `asar_extraction` entry's `available` field.
Brackets mark optional arguments; do not type the brackets. For a single
artifact use its file as the root. When a capture contains multiple files,
pass the reported artifact index instead of relying on the default.

Ordinary metadata can omit paths, literal values, identifiers and raw source.
Do not treat omitted or redacted fields as empty. Export, rewrite and import
operations have different disclosure and write behavior; they are not
fallbacks for read-only inspection. Report the operation, source type or
producer profile, selected indexes, observed coverage and any refusals.
