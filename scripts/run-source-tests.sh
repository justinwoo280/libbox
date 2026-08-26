#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"
parse_dir_args "$@"
require_source_dir

[[ -x "$SOURCE_DIR/test/ffi/run_tests.sh" ]] || die "FFI test runner is missing from source checkout"

"$SCRIPT_DIR/patch-go-runtime.sh" --dir "$SOURCE_DIR"
make_arguments=()
if [[ -n "${FFI_TARGETS:-}" ]]; then
	make_arguments+=("FFI_TARGETS=$FFI_TARGETS")
fi
make -C "$SOURCE_DIR" "${make_arguments[@]}" lib_cgo
if [[ "${MINIFY_ARTIFACTS:-1}" == 1 ]]; then
	"$SCRIPT_DIR/minify-artifacts.sh" --dir "$SOURCE_DIR"
fi
ffi_targets=()
if [[ -n "${FFI_TARGETS:-}" ]]; then
	read -r -a ffi_targets <<< "$FFI_TARGETS"
fi
FFI_SOAK_SECONDS="$FFI_SOAK_SECONDS" \
	FFI_TEST_TIMEOUT_SECONDS="$FFI_TEST_TIMEOUT_SECONDS" \
	"$SOURCE_DIR/test/ffi/run_tests.sh" "${ffi_targets[@]}"
