#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"

ARTIFACT_DIR=""
USE_UPX="${USE_UPX:-0}"

while [[ $# -gt 0 ]]; do
	case "$1" in
	--dir)
		[[ $# -ge 2 ]] || die "--dir requires a directory"
		ARTIFACT_DIR="$2/dist/ffi"
		shift 2
		;;
	--artifacts)
		[[ $# -ge 2 ]] || die "--artifacts requires a directory"
		ARTIFACT_DIR="$2"
		shift 2
		;;
	--no-upx)
		USE_UPX=0
		shift
		;;
	*)
		die "unknown argument: $1"
		;;
	esac
done

[[ -n "$ARTIFACT_DIR" ]] || ARTIFACT_DIR="${FFI_ARTIFACT_DIR:-$SOURCE_DIR/dist/ffi}"
[[ -d "$ARTIFACT_DIR" ]] || die "artifact directory not found: $ARTIFACT_DIR"
command -v zig >/dev/null 2>&1 || die "zig is required for architecture-independent ELF stripping"
if [[ "$USE_UPX" == 1 ]]; then
	command -v upx >/dev/null 2>&1 || die "upx is required (use --no-upx to disable packing)"
fi

for library in "$ARTIFACT_DIR"/libsingbox-*.so; do
	[[ -f "$library" ]] || die "no shared libraries found in $ARTIFACT_DIR"
	temporary="$library.minified"
	zig objcopy --strip-all "$library" "$temporary"
	mv "$temporary" "$library"
	if [[ "$USE_UPX" == 1 && "$library" == *-glibc.so ]]; then
		chmod +x "$library"
		upx --best --lzma --android-shlib "$library"
	elif [[ "$USE_UPX" == 1 ]]; then
		echo "skipping UPX for unsupported musl shared library: $(basename "$library")"
	fi
done

(cd "$ARTIFACT_DIR" && sha256sum libsingbox-*.so > SHA256SUMS)
ls -lh "$ARTIFACT_DIR"/libsingbox-*.so
