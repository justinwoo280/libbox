#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"
parse_dir_args "$@"

patch_file="$ROOT/patches/go_musl_cshared.patch"
[[ -f "$patch_file" ]] || die "Go runtime patch not found: $patch_file"
command -v go >/dev/null 2>&1 || die "go is required"
command -v patch >/dev/null 2>&1 || die "patch is required"

goroot="${GOROOT_OVERRIDE:-$(go env GOROOT)}"
[[ -d "$goroot/src/runtime" ]] || die "invalid GOROOT: $goroot"

if patch --batch --forward -p1 -d "$goroot" --dry-run --silent < "$patch_file" >/dev/null 2>&1; then
	patch --batch --forward -p1 -d "$goroot" --silent < "$patch_file"
	echo "patched Go runtime: $goroot"
elif patch --batch --reverse -p1 -d "$goroot" --dry-run --silent < "$patch_file" >/dev/null 2>&1; then
	echo "Go runtime patch already applied: $goroot"
else
	die "Go runtime patch does not apply cleanly to $goroot"
fi
