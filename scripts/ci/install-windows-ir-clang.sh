#!/usr/bin/env bash
set -euo pipefail

root="$(cygpath -u "${RUNNER_TEMP:?}")/neverd-ir-clang"
archive="$root/llvm.tar.zst"
mkdir -p "$root"
trap 'rm -f -- "$archive"' EXIT
curl --fail --silent --show-error --location --retry 3 \
  'https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.6/clang%2Bllvm-23.1.6-x86_64-pc-windows-msvc.tar.zst' \
  --output "$archive"
digest=7623f582089983c1cb51030cf1996514b19464e5669099571b399e8543770155
printf '%s *%s\n' "$digest" "$archive" | sha256sum --strict --check

# The release uses a longer zstd window than the runner's tar accepts directly.
7z x -so "$archive" | tar -x -f - -C "$root" --strip-components=1 --wildcards \
  '*/bin/clang.exe' '*/lib/clang/*'

clang="$root/bin/clang.exe"
"$clang" --version
"$clang" -Wno-override-module -x ir -c - -o "$root/reader.obj" <<'IR'
declare void @update(ptr captures(none)) memory(readwrite, inaccessiblemem: none, target_mem: none)
IR
printf 'NEVERD_IR_CLANG=%s\n' "$(cygpath -m "$clang")" >> "${GITHUB_ENV:?}"
