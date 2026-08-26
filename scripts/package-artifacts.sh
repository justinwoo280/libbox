#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"

ARCH=""
OUTPUT_DIR="${PACKAGE_OUTPUT_DIR:-$ROOT/dist}"

while [[ $# -gt 0 ]]; do
	case "$1" in
	--dir)
		[[ $# -ge 2 ]] || die "--dir requires a source directory"
		SOURCE_DIR="$2"
		shift 2
		;;
	--arch)
		[[ $# -ge 2 ]] || die "--arch requires arm64 or amd64"
		ARCH="$2"
		shift 2
		;;
	--output)
		[[ $# -ge 2 ]] || die "--output requires a directory"
		OUTPUT_DIR="$2"
		shift 2
		;;
	*) die "unknown argument: $1" ;;
	esac
done

case "$ARCH" in arm64|amd64) ;; *) die "--arch must be arm64 or amd64" ;; esac
[[ -d "$SOURCE_DIR/.git" ]] || die "source checkout not found: $SOURCE_DIR"

artifact_dir="$SOURCE_DIR/dist/ffi"
header="$artifact_dir/singbox.h"
[[ -s "$header" ]] || die "required artifact missing: $header"

source_commit="$(git -C "$SOURCE_DIR" rev-parse HEAD)"
source_epoch="$(git -C "$SOURCE_DIR" show -s --format=%ct HEAD)"
safe_ref="$(printf '%s' "${SOURCE_REF:-$SOURCE_BRANCH}" | tr -c 'A-Za-z0-9._-' '-')"
staging="$(mktemp -d)"
trap 'rm -rf "$staging"' EXIT
mkdir -p "$OUTPUT_DIR"
rm -f "$OUTPUT_DIR/libbox-$safe_ref-$ARCH"*.tar.xz "$OUTPUT_DIR/libbox-$safe_ref-$ARCH"*.tar.xz.sha256

for libc in glibc musl; do
	target="$ARCH-$libc"
	library="$artifact_dir/libsingbox-$target.so"
	[[ -s "$library" ]] || die "required artifact missing: $library"
	package_name="libbox-$safe_ref-$target"
	package_root="$staging/$package_name"
	mkdir -p "$package_root"
	cp "$library" "$header" "$package_root/"
	cp "$ROOT/docs/python-loader-test.md" "$package_root/RUNTIME-NOTES.md"
	[[ ! -f "$SOURCE_DIR/LICENSE" ]] || cp "$SOURCE_DIR/LICENSE" "$package_root/LICENSE"
	go version -m "$library" > "$package_root/GO-MODULES.txt"

	(
		cd "$ROOT/patches"
		while IFS= read -r patch || [[ -n "$patch" ]]; do
			[[ -z "$patch" || "$patch" == \#* ]] && continue
			sha256sum "$patch"
		done < series
		sha256sum go_musl_cshared.patch
	) > "$package_root/PATCHSET-SHA256SUMS"

	cat > "$package_root/BUILD-METADATA.txt" <<EOF
source_repository=${SOURCE_REPOSITORY}
source_ref=${SOURCE_REF:-$SOURCE_BRANCH}
source_commit=${source_commit}
automation_commit=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || printf 'uncommitted')
architecture=${ARCH}
libc=${libc}
go_version=$(go version)
zig_version=$(zig version)
build_tags=$(tr -d '\n' < "$SOURCE_DIR/release/DEFAULT_BUILD_TAGS_OTHERS")
symbol_stripping=zig objcopy --strip-all
upx=false
EOF

	(cd "$package_root" && sha256sum "$(basename "$library")" singbox.h > SHA256SUMS)
	archive="$OUTPUT_DIR/$package_name.tar.xz"
	tar --sort=name --mtime="@$source_epoch" --owner=0 --group=0 --numeric-owner \
		-C "$staging" -cJf "$archive" "$package_name"
	echo "packaged: $archive"
	ls -lh "$archive"
done
