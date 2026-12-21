#!/usr/bin/env sh
# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
# Slate task entry point: ./tools/slate.sh <task> [options]. `setup` installs the pinned toolchain.
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(CDPATH= cd -- "$script_dir/.." && pwd)
lock_file="$script_dir/environment/toolchain.lock.json"

case "$(uname -s)" in
    Linux) ;;
    *)
        printf 'Slate POSIX wrapper requires Linux; found %s\n' "$(uname -s)" >&2
        exit 1
        ;;
esac

case "$(uname -m)" in
    x86_64|amd64) platform_id="linux-x86_64" ;;
    aarch64|arm64) platform_id="linux-aarch64" ;;
    *)
        printf 'Unsupported Linux architecture: %s\n' "$(uname -m)" >&2
        exit 1
        ;;
esac

toolchain="${SLATE_TOOLCHAIN_DIR:-$repo_root/.toolchain}"

# Extract the platform's Python package and executable path from the lock without external JSON tools.
eval "$(awk -v target="$platform_id" '
    function unquote(s) {
        sub(/^[^:]*:[ \t]*"/, "", s)
        sub(/",?[ \t]*$/, "", s)
        return s
    }
    function number(s) {
        sub(/^[^:]*:[ \t]*/, "", s)
        sub(/,?[ \t]*$/, "", s)
        return s
    }
    $0 ~ "^    \"" target "\": \\{$" { in_platform = 1; next }
    in_platform && /^    \}[,]?$/ { in_platform = 0; next }
    in_platform && /^      "packages": \[$/ { in_packages = 1; next }
    in_packages && /^      \][,]?$/ { in_packages = 0; next }
    in_packages && /^        \{$/ { pkg_id = ""; pkg_url = ""; pkg_sha = ""; pkg_dst = ""; pkg_strip = 0; next }
    in_packages && /"id":/ { pkg_id = unquote($0); next }
    in_packages && /"url":/ { pkg_url = unquote($0); next }
    in_packages && /"sha256":/ { pkg_sha = unquote($0); next }
    in_packages && /"destination":/ { pkg_dst = unquote($0); next }
    in_packages && /"stripComponents":/ { pkg_strip = number($0); next }
    in_packages && /^        \}[,]?$/ {
        if (pkg_id ~ /^python-/ && py_id == "") {
            py_id = pkg_id; py_url = pkg_url; py_sha = pkg_sha; py_dst = pkg_dst; py_strip = pkg_strip
        }
        next
    }
    in_platform && /^      "toolPaths": \{$/ { in_paths = 1; next }
    in_paths && /^      \}[,]?$/ { in_paths = 0; next }
    in_paths && /"python":/ { py_path = unquote($0); next }
    END {
        printf "py_id=\x27%s\x27\n", py_id
        printf "py_url=\x27%s\x27\n", py_url
        printf "py_sha=\x27%s\x27\n", py_sha
        printf "py_dst=\x27%s\x27\n", py_dst
        printf "py_strip=\x27%s\x27\n", py_strip
        printf "py_path=\x27%s\x27\n", py_path
    }
' "$lock_file")"

if [ -z "$py_path" ]; then
    printf 'Failed to locate Python tool path for %s in %s\n' "$platform_id" "$lock_file" >&2
    exit 1
fi

python_bin="$toolchain/$py_path"

if [ "$#" -gt 0 ] && [ "$1" = "setup" ]; then
    if [ -z "$py_id" ] || [ -z "$py_url" ] || [ -z "$py_sha" ]; then
        printf 'Failed to locate Python package for %s in %s\n' "$platform_id" "$lock_file" >&2
        exit 1
    fi
    marker="$toolchain/.packages/$py_id"
    installed=0
    if [ -x "$python_bin" ] && [ -f "$marker" ]; then
        if [ "$(tr -d ' \t\r\n' < "$marker")" = "$py_sha" ]; then
            installed=1
        fi
    fi
    if [ "$installed" -eq 0 ]; then
        archive="$toolchain/.cache/${py_url##*/}"
        mkdir -p "$toolchain/.cache"
        printf 'GET  %s\n' "$py_id"
        if command -v curl >/dev/null 2>&1; then
            curl -fsSL -A "slate-setup" -o "$archive" "$py_url"
        elif command -v wget >/dev/null 2>&1; then
            wget -q -U "slate-setup" -O "$archive" "$py_url"
        else
            printf 'Neither curl nor wget is available to fetch %s\n' "$py_url" >&2
            exit 1
        fi
        actual_sha=$(sha256sum "$archive" | awk '{print $1}')
        if [ "$actual_sha" != "$py_sha" ]; then
            rm -f "$archive"
            printf 'SHA-256 mismatch for %s\n' "$py_url" >&2
            exit 1
        fi
        destination="$toolchain/$py_dst"
        rm -rf "$destination"
        mkdir -p "$destination"
        tar -xzf "$archive" --strip-components="$py_strip" -C "$destination"
        rm -f "$archive"
        mkdir -p "$toolchain/.packages"
        printf '%s\n' "$py_sha" > "$marker"
    fi
elif [ ! -x "$python_bin" ]; then
    printf 'The pinned toolchain is not installed. Run: ./tools/slate.sh setup\n' >&2
    exit 1
fi

exec "$python_bin" -I -S "$script_dir/slate.py" "$@"
