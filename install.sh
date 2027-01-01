#!/bin/sh
# NeverD CLI installer
# Usage: curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
#
# Environment variables:
#   NEVERD_INSTALL_DIR     Override install directory (default: ~/.neverd)
#   NEVERD_CHANNEL         nightly or stable (default: nightly)
#   NEVERD_VERSION         Install a specific tag (vX.Y.Z or vX.Y.Z-nightly.YYYYMMDD)
#   NEVERD_NO_MODIFY_PATH  Set to 1 to skip shell profile modification
set -eu

REPO="NeverSight/NeverD"
DEFAULT_INSTALL_DIR="$HOME/.neverd"
TMP_DIR=""

say() { printf '%s\n' "$*"; }
err() { say "error: $*" >&2; exit 1; }

need_cmd() {
  if ! command -v "$1" > /dev/null 2>&1; then
    err "need '$1' (command not found)"
  fi
}

cleanup() {
  if [ -n "$TMP_DIR" ] && [ -d "$TMP_DIR" ]; then
    rm -rf "$TMP_DIR"
  fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

detect_os() {
  case "$(uname -s)" in
    Darwin) echo "macos" ;;
    Linux)  echo "linux" ;;
    *)      err "unsupported OS: $(uname -s) — on Windows, run in PowerShell: irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex" ;;
  esac
}

detect_arch() {
  case "$(uname -m)" in
    x86_64|amd64)  echo "x86_64" ;;
    aarch64|arm64) echo "arm64" ;;
    *)             err "unsupported architecture: $(uname -m)" ;;
  esac
}

validate_platform() {
  platform_os=$1
  platform_arch=$2
  case "${platform_os}-${platform_arch}" in
    linux-x86_64|linux-arm64|macos-arm64) ;;
    *) err "unsupported platform: ${platform_os}-${platform_arch} — use a manual release archive if available" ;;
  esac
}

cli_asset_name() {
  asset_release=$1
  asset_os=$2
  asset_arch=$3
  echo "neverd-${asset_release}-cli-${asset_os}-${asset_arch}.tar.xz"
}

normalize_version() {
  normalized_version=$1
  case "$normalized_version" in
    v*) ;;
    *) normalized_version="v${normalized_version}" ;;
  esac
  if ! printf '%s\n' "$normalized_version" | awk '
    /^v[0-9]+\.[0-9]+\.[0-9]+$/ { valid = 1 }
    /^v[0-9]+\.[0-9]+\.[0-9]+-nightly\.[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]$/ { valid = 1 }
    END { exit !valid }
  '; then
    err "invalid version '${normalized_version}' — expected vMAJOR.MINOR.PATCH or vMAJOR.MINOR.PATCH-nightly.YYYYMMDD"
  fi
  echo "$normalized_version"
}

release_id_from_tag() {
  tag_value=$1
  case "$tag_value" in
    v*|V*) echo "${tag_value#?}" ;;
    *) echo "$tag_value" ;;
  esac
}

channel_manifest_url() {
  if [ -n "${NEVERD_UPDATE_MANIFEST_URL:-}" ]; then
    echo "$NEVERD_UPDATE_MANIFEST_URL"
    return
  fi
  echo "https://github.com/${REPO}/releases/download/update-channel-${NEVERD_CHANNEL}/update-manifest.json"
}

releases_api_url() {
  if [ -n "${NEVERD_UPDATE_RELEASES_API_URL:-}" ]; then
    echo "$NEVERD_UPDATE_RELEASES_API_URL"
    return
  fi
  echo "https://api.github.com/repos/${REPO}/releases?per_page=50"
}

json_string_field() {
  json_file=$1
  json_key=$2
  awk -v key="$json_key" '
    $0 ~ "\"" key "\"[[:space:]]*:" {
      line = $0
      sub("^.*\"" key "\"[[:space:]]*:[[:space:]]*\"", "", line)
      sub("\".*$", "", line)
      print line
      exit
    }
  ' "$json_file"
}

manifest_cli_asset() {
  manifest_file=$1
  wanted_asset=$2
  awk -v target="$wanted_asset" '
    /"name"[[:space:]]*:/ {
      line = $0
      sub(/^.*"name"[[:space:]]*:[[:space:]]*"/, "", line)
      sub(/".*$/, "", line)
      name = line
    }
    /"url"[[:space:]]*:/ {
      line = $0
      sub(/^.*"url"[[:space:]]*:[[:space:]]*"/, "", line)
      sub(/".*$/, "", line)
      url = line
    }
    /"sha256"[[:space:]]*:/ {
      line = $0
      sub(/^.*"sha256"[[:space:]]*:[[:space:]]*"/, "", line)
      sub(/".*$/, "", line)
      sha = line
      if (name == target && url != "" && sha != "") {
        print url
        print sha
        exit
      }
    }
  ' "$manifest_file"
}

github_release_with_asset() {
  listing_file=$1
  wanted_asset=$2
  wanted_channel=$3
  awk -v target="$wanted_asset" -v channel="$wanted_channel" '
    /"tag_name"[[:space:]]*:/ {
      line = $0
      sub(/^.*"tag_name"[[:space:]]*:[[:space:]]*"/, "", line)
      sub(/".*$/, "", line)
      tag = line
    }
    /"draft"[[:space:]]*:/ {
      draft = ($0 ~ /"draft"[[:space:]]*:[[:space:]]*true/)
    }
    /"name"[[:space:]]*:/ {
      line = $0
      sub(/^.*"name"[[:space:]]*:[[:space:]]*"/, "", line)
      sub(/".*$/, "", line)
      if (line == target && !draft) {
        nightly = (tag ~ /-nightly\./)
        if (channel == "nightly" || !nightly) {
          print tag
          exit
        }
      }
    }
  ' "$listing_file"
}

sha256_file() {
  checksum_path=$1
  if command -v sha256sum > /dev/null 2>&1; then
    sha256sum "$checksum_path" | awk '{ print $1 }'
  elif command -v shasum > /dev/null 2>&1; then
    shasum -a 256 "$checksum_path" | awk '{ print $1 }'
  else
    err "need 'sha256sum' or 'shasum' to verify the release archive"
  fi
}

verify_digest() {
  archive_path=$1
  expected=$2
  actual=$(sha256_file "$archive_path")
  if [ "$actual" != "$expected" ]; then
    err "checksum verification failed"
  fi
  say "Checksum verified."
}

download() {
  download_url=$1
  download_dest=$2
  if ! curl -fSL --progress-bar "$download_url" -o "$download_dest"; then
    return 1
  fi
}

resolve_from_manifest() {
  wanted_asset=$1
  manifest_url=$(channel_manifest_url)
  manifest_path="${TMP_DIR}/update-manifest.json"
  if ! curl -fsSL "$manifest_url" -o "$manifest_path"; then
    return 1
  fi
  manifest_tag=$(json_string_field "$manifest_path" "tag")
  manifest_release=$(json_string_field "$manifest_path" "release_id")
  if [ -z "$manifest_release" ] && [ -n "$manifest_tag" ]; then
    manifest_release=$(release_id_from_tag "$manifest_tag")
  fi
  if [ -z "$manifest_release" ]; then
    return 1
  fi
  resolved_asset=$(cli_asset_name "$manifest_release" "$RESOLVE_OS" "$RESOLVE_ARCH")
  if [ "$resolved_asset" != "$wanted_asset" ] && [ -n "$wanted_asset" ]; then
    resolved_asset=$wanted_asset
  fi
  asset_info=$(manifest_cli_asset "$manifest_path" "$resolved_asset")
  asset_url=$(printf '%s\n' "$asset_info" | awk 'NR == 1 { print }')
  asset_sha=$(printf '%s\n' "$asset_info" | awk 'NR == 2 { print }')
  if [ -z "$asset_url" ] || [ -z "$asset_sha" ]; then
    return 1
  fi
  RESOLVED_TAG=${manifest_tag:-v$manifest_release}
  RESOLVED_ASSET=$resolved_asset
  RESOLVED_URL=$asset_url
  RESOLVED_SHA=$asset_sha
  return 0
}

resolve_from_github() {
  wanted_tag=$1
  wanted_os=$2
  wanted_arch=$3
  listing_path="${TMP_DIR}/releases.json"
  if [ -n "$wanted_tag" ]; then
    RESOLVED_TAG=$wanted_tag
  else
    if ! curl -fsSL \
      -H 'Accept: application/vnd.github+json' \
      -H 'X-GitHub-Api-Version: 2022-11-28' \
      "$(releases_api_url)" -o "$listing_path"; then
      err "failed to query GitHub releases"
    fi
    # The listing does not know the asset name until the tag is known, so
    # pick the newest matching tag first, then form the CLI asset name.
    candidate=$(awk -v channel="$NEVERD_CHANNEL" '
      /"tag_name"[[:space:]]*:/ {
        line = $0
        sub(/^.*"tag_name"[[:space:]]*:[[:space:]]*"/, "", line)
        sub(/".*$/, "", line)
        tag = line
      }
      /"draft"[[:space:]]*:/ {
        draft = ($0 ~ /"draft"[[:space:]]*:[[:space:]]*true/)
      }
      /"prerelease"[[:space:]]*:/ {
        if (!draft && tag != "") {
          nightly = (tag ~ /-nightly\./)
          if (channel == "nightly" || !nightly) {
            print tag
            exit
          }
        }
      }
    ' "$listing_path")
    if [ -z "$candidate" ]; then
      err "failed to determine latest ${NEVERD_CHANNEL} release — set NEVERD_VERSION manually"
    fi
    RESOLVED_TAG=$candidate
  fi
  release_id=$(release_id_from_tag "$RESOLVED_TAG")
  RESOLVED_ASSET=$(cli_asset_name "$release_id" "$wanted_os" "$wanted_arch")
  download_base=${NEVERD_DOWNLOAD_BASE:-"https://github.com/${REPO}/releases/download"}
  RESOLVED_URL="${download_base}/${RESOLVED_TAG}/${RESOLVED_ASSET}"
  sums_path="${TMP_DIR}/SHA256SUMS"
  if ! curl -fsSL "${download_base}/${RESOLVED_TAG}/SHA256SUMS" -o "$sums_path"; then
    err "failed to download SHA256SUMS for ${RESOLVED_TAG}"
  fi
  RESOLVED_SHA=$(awk -v target="$RESOLVED_ASSET" '
    $2 == target || $2 == "*" target { print $1; exit }
  ' "$sums_path")
  if [ -z "$RESOLVED_SHA" ]; then
    err "SHA256SUMS has no entry for '${RESOLVED_ASSET}'"
  fi
}

preserve_user_data() {
  old_root=$1
  new_root=$2
  if [ ! -d "$old_root" ]; then
    return
  fi
  for entry in "$old_root"/* "$old_root"/.[!.]* "$old_root"/..?*; do
    [ -e "$entry" ] || continue
    name=$(basename "$entry")
    if [ ! -e "${new_root}/${name}" ]; then
      cp -R "$entry" "${new_root}/${name}"
    fi
  done
}

install_payload() {
  extract_dir=$1
  install_dir=$2
  payload=$extract_dir
  if [ ! -e "${extract_dir}/bin" ]; then
    set -- "$extract_dir"/*
    if [ "$#" -eq 1 ] && [ -d "$1" ]; then
      payload=$1
    fi
  fi
  if [ ! -f "${payload}/bin/neverd" ]; then
    err "archive is valid but bin/neverd was not found"
  fi
  chmod +x "${payload}/bin/neverd"
  for terminal_tool in neverd-harness-tui neverd-harness neverd-harness-python; do
    if [ -f "${payload}/bin/${terminal_tool}" ]; then
      chmod +x "${payload}/bin/${terminal_tool}"
    fi
  done
  parent=$(dirname "$install_dir")
  mkdir -p "$parent"
  staging="${install_dir}.install-new.$$"
  backup="${install_dir}.install-old.$$"
  rm -rf "$staging" "$backup"
  mkdir -p "$staging"
  cp -R "${payload}/." "$staging/"
  preserve_user_data "$install_dir" "$staging"
  if [ -d "$install_dir" ]; then
    mv "$install_dir" "$backup"
  fi
  if ! mv "$staging" "$install_dir"; then
    if [ -d "$backup" ]; then
      mv "$backup" "$install_dir"
    fi
    err "failed to swap the new CLI install into ${install_dir}"
  fi
  rm -rf "$backup"
}

detect_login_shell() {
  if [ -n "${SHELL:-}" ]; then
    printf '%s\n' "$SHELL"
    return
  fi
  login_user=$(id -un 2>/dev/null || true)
  login_user=${login_user:-${USER:-}}
  login_record=""
  login_shell=""
  if [ -n "$login_user" ]; then
    if [ "$(uname -s)" = "Darwin" ] && command -v dscl > /dev/null 2>&1; then
      login_shell=$(dscl . -read "/Users/$login_user" UserShell 2>/dev/null |
        awk '$1 == "UserShell:" { print $2; exit }') || login_shell=""
    else
      if command -v getent > /dev/null 2>&1; then
        login_record=$(getent passwd "$login_user" 2>/dev/null || true)
      fi
      if [ -z "$login_record" ] && [ -r /etc/passwd ]; then
        login_record=$(awk -F: -v user="$login_user" '$1 == user { print; exit }' /etc/passwd)
      fi
      login_shell=$(printf '%s\n' "$login_record" | awk -F: -v user="$login_user" '
        $1 == user && NF >= 7 { print $7; exit }')
    fi
  fi
  case "${login_shell##*/}" in
    nologin|false|"") ;;
    *) printf '%s\n' "$login_shell"; return ;;
  esac

  # Some environments have no account entry. Look for the shell that started
  # the installer; with curl | sh the installer itself is only an intermediate.
  if command -v ps > /dev/null 2>&1; then
    parent_pid=${PPID:-}
    parent_hops=0
    case "$parent_pid" in ''|*[!0-9]*) parent_pid=1 ;; esac
    while [ "$parent_pid" -gt 1 ] && [ "$parent_hops" -lt 12 ]; do
      parent_info=$(ps -o ppid= -o comm= -p "$parent_pid" 2>/dev/null || true)
      [ -n "$parent_info" ] || break
      parent_name=$(printf '%s\n' "$parent_info" | awk '{ $1=""; sub(/^[ \t]+/, ""); print; exit }')
      parent_name=${parent_name##*/}
      parent_name=${parent_name#-}
      case "$parent_name" in
        bash|zsh|fish) printf '%s\n' "$parent_name"; return ;;
      esac
      parent_pid=$(printf '%s\n' "$parent_info" | awk '{ print $1; exit }')
      case "$parent_pid" in ''|*[!0-9]*) break ;; esac
      parent_hops=$((parent_hops + 1))
    done
  fi
  printf '%s\n' /bin/sh
}

append_path_profile() {
  profile_file=$1
  profile_kind=$2
  if [ -f "$profile_file" ] && grep -F "$path_bin_dir" "$profile_file" > /dev/null 2>&1; then
    return
  fi
  say "Adding ${path_bin_dir} to PATH in ${profile_file}"
  # Keep PATH literal so the shell expands it when it starts.
  # shellcheck disable=SC2016
  case "$profile_kind" in
    fish)
      mkdir -p "$(dirname "$profile_file")"
      printf '\n# NeverD\nset -gx PATH "%s" $PATH\n' "$path_bin_dir" >> "$profile_file"
      ;;
    bash-login)
      printf '\n# NeverD\ncase ":$PATH:" in\n  *:"%s":*) ;;\n  *) export PATH="%s:$PATH" ;;\nesac\n' \
        "$path_bin_dir" "$path_bin_dir" >> "$profile_file"
      ;;
    *)
      printf '\n# NeverD\nexport PATH="%s:$PATH"\n' "$path_bin_dir" >> "$profile_file"
      ;;
  esac
}

add_to_path() {
  path_bin_dir=$1
  if [ "${NEVERD_NO_MODIFY_PATH:-0}" = "1" ]; then
    return
  fi
  case ":${PATH}:" in
    *":${path_bin_dir}:"*) return ;;
  esac
  path_shell=$(detect_login_shell)
  path_shell_name=$(basename "$path_shell")
  case "$path_shell_name" in
    zsh)
      append_path_profile "$HOME/.zshrc" posix
      ;;
    bash)
      # Interactive non-login shells read .bashrc. Login shells (including
      # macOS Terminal) read the first of these files, so do not create a new
      # .bash_profile that would hide an existing profile.
      append_path_profile "$HOME/.bashrc" posix
      if [ -f "$HOME/.bash_profile" ]; then
        path_profile="$HOME/.bash_profile"
      elif [ -f "$HOME/.bash_login" ]; then
        path_profile="$HOME/.bash_login"
      elif [ -f "$HOME/.profile" ]; then
        path_profile="$HOME/.profile"
      elif [ "$(uname -s)" = "Darwin" ]; then
        path_profile="$HOME/.bash_profile"
      else
        path_profile="$HOME/.profile"
      fi
      append_path_profile "$path_profile" bash-login
      ;;
    fish)
      append_path_profile "${XDG_CONFIG_HOME:-$HOME/.config}/fish/config.fish" fish
      ;;
    *)
      append_path_profile "$HOME/.profile" posix
      ;;
  esac
}

main() {
  NEVERD_CHANNEL=${NEVERD_CHANNEL:-nightly}
  case "$NEVERD_CHANNEL" in
    nightly|stable) ;;
    *) err "NEVERD_CHANNEL must be nightly or stable" ;;
  esac

  RESOLVE_OS=$(detect_os)
  RESOLVE_ARCH=$(detect_arch)
  validate_platform "$RESOLVE_OS" "$RESOLVE_ARCH"

  need_cmd curl
  need_cmd tar
  need_cmd mkdir
  need_cmd mktemp
  need_cmd awk

  TMP_DIR=$(mktemp -d)
  requested=${NEVERD_VERSION:-}
  if [ -n "$requested" ]; then
    requested=$(normalize_version "$requested")
    resolve_from_github "$requested" "$RESOLVE_OS" "$RESOLVE_ARCH"
  else
    wanted=""
    if ! resolve_from_manifest "$wanted"; then
      resolve_from_github "" "$RESOLVE_OS" "$RESOLVE_ARCH"
    fi
  fi

  install_dir=${NEVERD_INSTALL_DIR:-$DEFAULT_INSTALL_DIR}
  say ""
  say "  NeverD CLI installer"
  say "  ────────────────────"
  say "  Version:   ${RESOLVED_TAG}"
  say "  Channel:   ${NEVERD_CHANNEL}"
  say "  Platform:  ${RESOLVE_OS}-${RESOLVE_ARCH}"
  say "  Install:   ${install_dir}"
  say ""

  archive_path="${TMP_DIR}/${RESOLVED_ASSET}"
  say "Downloading ${RESOLVED_ASSET}..."
  if ! download "$RESOLVED_URL" "$archive_path"; then
    err "download failed — check that ${RESOLVED_TAG} has asset ${RESOLVED_ASSET}"
  fi
  verify_digest "$archive_path" "$RESOLVED_SHA"

  extract_dir="${TMP_DIR}/extract"
  mkdir -p "$extract_dir"
  tar -xJf "$archive_path" -C "$extract_dir"
  install_payload "$extract_dir" "$install_dir"

  if [ "$RESOLVE_OS" = "macos" ] && command -v xattr > /dev/null 2>&1; then
    xattr -dr com.apple.quarantine "$install_dir" 2>/dev/null || true
  fi

  add_to_path "${install_dir}/bin"

  say ""
  say "Done! NeverD ${RESOLVED_TAG} CLI is installed."
  if [ -x "${install_dir}/bin/neverd-harness-tui" ]; then
    say "Terminal workspace: neverd-harness-tui or ndh-tui"
  fi
  skill_path="${install_dir%/}/bin/skills/neverd-cli/SKILL.md"
  if [ -f "$skill_path" ]; then
    case "$skill_path" in
      /*) ;;
      *) skill_path="$PWD/$skill_path" ;;
    esac
    say "AI skill: ${skill_path}"
  fi
  say ""
  case ":${PATH}:" in
    *":${install_dir}/bin:"*) ;;
    *)
      say "Restart your shell or run:"
      say "  export PATH=\"${install_dir}/bin:\$PATH\""
      say ""
      ;;
  esac
  say "Update later with the same installer, or run:"
  say "  neverd update"
  say ""
  say "Quick start:"
  say "  neverd --version"
  say "  neverd decompile -o out.c binary"
}

main "$@"
