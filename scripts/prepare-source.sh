#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"

SOURCE_REF="$SOURCE_BRANCH"
parse_dir_args "$@"

if [[ -d "$SOURCE_DIR/.git" ]]; then
	[[ -z "$(git -C "$SOURCE_DIR" status --porcelain)" ]] || die "source checkout is dirty: $SOURCE_DIR"
	rm -f "$SOURCE_DIR/.git/libbox-prepared"
	git -C "$SOURCE_DIR" fetch --tags origin "$SOURCE_REF"
	git -C "$SOURCE_DIR" checkout --detach FETCH_HEAD
else
	parent="$(dirname "$SOURCE_DIR")"
	[[ -d "$parent" ]] || die "source parent directory does not exist: $parent"
	git clone --filter=blob:none --no-checkout "$SOURCE_REPOSITORY" "$SOURCE_DIR"
	git -C "$SOURCE_DIR" fetch --tags origin "$SOURCE_REF"
	git -C "$SOURCE_DIR" checkout --detach FETCH_HEAD
fi

patch_list="$ROOT/patches/series"
if [[ -f "$patch_list" ]]; then
	while IFS= read -r patch_name || [[ -n "$patch_name" ]]; do
		[[ -z "$patch_name" || "$patch_name" == \#* ]] && continue
		patch="$ROOT/patches/$patch_name"
		[[ -f "$patch" ]] || die "patch listed in series does not exist: $patch"
		git -C "$SOURCE_DIR" apply --3way --whitespace=error "$patch"
	done < "$patch_list"
fi

touch "$SOURCE_DIR/.git/libbox-prepared"

echo "prepared source: $SOURCE_DIR"
git -C "$SOURCE_DIR" rev-parse HEAD
