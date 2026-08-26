#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CONFIG_FILE="${LIBBOX_CONFIG_FILE:-$ROOT/config/source.env}"

if [[ -f "$CONFIG_FILE" ]]; then
	# shellcheck disable=SC1090
	source "$CONFIG_FILE"
fi

SOURCE_REPOSITORY="${SOURCE_REPOSITORY:-https://github.com/justinwoo280/sing-box.git}"
SOURCE_BRANCH="${SOURCE_BRANCH:-1.13.x}"
SOURCE_DIR="${SOURCE_DIR:-/tmp/libbox-source}"
ALLOW_DIRTY_SOURCE="${ALLOW_DIRTY_SOURCE:-0}"
FFI_SOAK_SECONDS="${FFI_SOAK_SECONDS:-20}"
FFI_TEST_TIMEOUT_SECONDS="${FFI_TEST_TIMEOUT_SECONDS:-600}"

die() {
	echo "error: $*" >&2
	exit 1
}

require_source_dir() {
	[[ -d "$SOURCE_DIR/.git" ]] || die "source checkout not found: $SOURCE_DIR"
	if [[ "$ALLOW_DIRTY_SOURCE" != 1 ]] && [[ ! -f "$SOURCE_DIR/.git/libbox-prepared" ]] &&
		[[ -n "$(git -C "$SOURCE_DIR" status --porcelain)" ]]; then
		die "source checkout is dirty: $SOURCE_DIR (set ALLOW_DIRTY_SOURCE=1 deliberately)"
	fi
}

parse_dir_args() {
	while [[ $# -gt 0 ]]; do
		case "$1" in
		--dir)
			[[ $# -ge 2 ]] || die "--dir requires a path"
			SOURCE_DIR="$2"
			shift 2
			;;
		--ref)
			[[ $# -ge 2 ]] || die "--ref requires a branch or tag"
			SOURCE_REF="$2"
			shift 2
			;;
		*)
			die "unknown argument: $1"
			;;
		esac
	done
}
