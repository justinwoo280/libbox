#!/usr/bin/env bash
# Runs the FFI test suite (test/ffi/ffi_suite.c) against every build target:
# Matching host architectures run natively. On an arm64 host, amd64 targets
# retain a qemu-user compatibility path for local full-matrix testing. Release
# CI uses native arm64 and amd64 runners.
#
# Prerequisites (auto-checked): go, zig, qemu-x86_64-static, plus the runtime
# cache in dist/ffi-test-runtime (created by the fetch_runtimes step below).
#
# Usage: test/ffi/run_tests.sh [target ...]      (default: all targets)
#        FFI_SOAK_SECONDS=20 test/ffi/run_tests.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
FFI_DIR="$ROOT/dist/ffi"
FFI_DIR="${FFI_DIR_OVERRIDE:-$FFI_DIR}"
RUNTIME_DIR="$ROOT/dist/ffi-test-runtime"
SUITE_SRC="$ROOT/test/ffi/ffi_suite.c"
BUILD_DIR="$ROOT/dist/ffi-test-build"
SOAK="${FFI_SOAK_SECONDS:-8}"
RUN_TIMEOUT="${FFI_TEST_TIMEOUT_SECONDS:-240}"
STRICT_CFLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wno-unused-function)
case "$(uname -m)" in
aarch64) HOST_ARCH=arm64 ;;
x86_64) HOST_ARCH=amd64 ;;
*) echo "unsupported host architecture: $(uname -m)" >&2; exit 2 ;;
esac

EXPECTED_SYMBOLS=(
	singbox_check_config
	singbox_command_client_connect
	singbox_command_client_disconnect
	singbox_command_client_free
	singbox_command_client_get_system_proxy_status
	singbox_command_client_service_close
	singbox_command_client_service_reload
	singbox_command_client_set_system_proxy_enabled
	singbox_command_server_close
	singbox_command_server_reset_log
	singbox_command_server_set_service
	singbox_command_server_start
	singbox_command_server_write_message
	singbox_format_config
	singbox_free_string
	singbox_new_command_client
	singbox_new_command_server
	singbox_new_service
	singbox_service_close
	singbox_service_start
	singbox_setup
	singbox_version
)

pass=0
fail=0
declare -A results

need() {
	command -v "$1" >/dev/null 2>&1 || {
		echo "missing dependency: $1" >&2
		exit 2
	}
}

target_selected() {
	local candidate
	for candidate in "${targets[@]}"; do
		[ "$candidate" = "$1" ] && return 0
	done
	return 1
}

fetch_runtimes() {
	mkdir -p "$RUNTIME_DIR"
	if target_selected arm64-musl && [ ! -e "$RUNTIME_DIR/alpine-aarch64/lib/ld-musl-aarch64.so.1" ]; then
		echo ">> fetching alpine aarch64 musl 1.2.4"
		mkdir -p "$RUNTIME_DIR/alpine-aarch64"
		curl -fsSL "http://dl-cdn.alpinelinux.org/alpine/v3.18/main/aarch64/musl-1.2.4-r3.apk" |
			tar -xz -C "$RUNTIME_DIR/alpine-aarch64" 2>/dev/null
	fi
	if target_selected amd64-musl && [ ! -e "$RUNTIME_DIR/alpine-x86_64/lib/ld-musl-x86_64.so.1" ]; then
		echo ">> fetching alpine x86_64 musl 1.2.4"
		mkdir -p "$RUNTIME_DIR/alpine-x86_64"
		curl -fsSL "http://dl-cdn.alpinelinux.org/alpine/v3.18/main/x86_64/musl-1.2.4-r3.apk" |
			tar -xz -C "$RUNTIME_DIR/alpine-x86_64" 2>/dev/null
	fi
	if target_selected amd64-glibc && [ "$HOST_ARCH" != amd64 ] && [ ! -e "$RUNTIME_DIR/glibc-amd64/usr/lib/x86_64-linux-gnu/libc.so.6" ]; then
		echo ">> fetching debian amd64 glibc sysroot"
		local deb_url
		deb_url=$(curl -fsSL "http://ftp.debian.org/debian/pool/main/g/glibc/" |
			grep -o 'libc6_[0-9.]*-[0-9]*_amd64\.deb' | sort -Vu | tail -1)
		mkdir -p "$RUNTIME_DIR/glibc-amd64"
		(cd "$RUNTIME_DIR/glibc-amd64" &&
			curl -fsSLo libc6.deb "http://ftp.debian.org/debian/pool/main/g/glibc/$deb_url" &&
			ar x libc6.deb && tar -xf data.tar.*)
		(cd "$RUNTIME_DIR/glibc-amd64" &&
			ln -sfn usr/lib lib && ln -sfn usr/lib64 lib64)
	fi
	if target_selected amd64-musl && [ "$HOST_ARCH" != amd64 ] && [ ! -x "$RUNTIME_DIR/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc" ]; then
		echo ">> fetching musl.cc x86_64 cross toolchain"
		curl -fsSL https://musl.cc/x86_64-linux-musl-cross.tgz |
			tar -xz -C "$RUNTIME_DIR"
	fi
}

validate_artifact() {
	local target="$1"
	local arch="${target%%-*}"
	local libc="${target##*-}"
	local library="$FFI_DIR/libsingbox-$target.so"
	local machine
	local expected_symbols
	local actual_symbols

	[ -s "$library" ] || {
		echo "missing or empty artifact: $library" >&2
		return 1
	}
	case "$arch" in
	arm64) machine="AArch64" ;;
	amd64) machine="Advanced Micro Devices X86-64" ;;
	*) return 1 ;;
	esac
	readelf -h "$library" | grep -q 'Class:.*ELF64' || return 1
	readelf -h "$library" | grep -q 'Type:.*DYN' || return 1
	readelf -h "$library" | grep -q "Machine:.*$machine" || return 1
	readelf -W -l "$library" | grep -q 'GNU_RELRO' || return 1
	readelf -W -l "$library" | awk '$1 == "GNU_STACK" { found = 1; if ($7 ~ /E/) exit 1 } END { if (!found) exit 1 }' || return 1
	! readelf -d "$library" | grep -q 'TEXTREL' || return 1
	readelf -d "$library" | grep -q 'BIND_NOW' || return 1

	expected_symbols=$(printf '%s\n' "${EXPECTED_SYMBOLS[@]}" | sort)
	actual_symbols=$(nm -D --defined-only "$library" | awk '{ print $3 }' | grep '^singbox_' | sort)
	if [ "$actual_symbols" != "$expected_symbols" ]; then
		echo "public ABI symbol mismatch: $library" >&2
		diff -u <(printf '%s\n' "$expected_symbols") <(printf '%s\n' "$actual_symbols") >&2
		return 1
	fi

	if [ "$libc" = glibc ]; then
		readelf -d "$library" | grep -q 'Shared library: \[libc.so.6\]' || return 1
		local newest_glibc
		newest_glibc=$(readelf --version-info "$library" | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)
		[ -n "$newest_glibc" ] || return 1
		[ "$(printf '%s\n' GLIBC_2.34 "$newest_glibc" | sort -Vu | tail -1)" = GLIBC_2.34 ] || {
			echo "$library requires $newest_glibc (baseline is GLIBC_2.34)" >&2
			return 1
		}
	else
		[ "$(readelf -d "$library" | grep -o 'Shared library: \[[^]]*\]' | sort -u)" = 'Shared library: [libc.so]' ] || {
			echo "$library has unexpected musl dependencies" >&2
			readelf -d "$library" | grep NEEDED >&2
			return 1
		}
		! readelf --version-info "$library" | grep -q 'GLIBC_' || return 1
	fi
	printf 'artifact ok: %s (%s, %s)\n' "$target" "$machine" "$libc"
}

compile_header_fixtures() {
	local target="$1"
	local c_object="$BUILD_DIR/header-$target.o"
	local cxx_object="$BUILD_DIR/header-$target.opp"
	case "$target" in
	arm64-glibc)
		zig cc -target aarch64-linux-gnu.2.34 -std=c11 -Wall -Wextra -Werror \
			-Wno-unused-function -I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.c" -o "$c_object" &&
			zig c++ -target aarch64-linux-gnu.2.34 -std=c++17 -Wall -Wextra -Werror \
				-Wno-unused-function -I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.cc" -o "$cxx_object"
		;;
	amd64-glibc)
		zig cc -target x86_64-linux-gnu.2.34 -std=c11 -Wall -Wextra -Werror \
			-Wno-unused-function -I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.c" -o "$c_object" &&
			zig c++ -target x86_64-linux-gnu.2.34 -std=c++17 -Wall -Wextra -Werror \
				-Wno-unused-function -I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.cc" -o "$cxx_object"
		;;
	arm64-musl)
		musl-gcc -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
			-mno-outline-atomics -I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.c" -o "$c_object"
		;;
	amd64-musl)
		if [ "$HOST_ARCH" = amd64 ]; then
			musl-gcc -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
				-I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.c" -o "$c_object"
		else
			"$RUNTIME_DIR/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc" \
				-std=c11 -Wall -Wextra -Werror -Wno-unused-function \
				-I "$FFI_DIR" -c "$ROOT/test/ffi/header_compile.c" -o "$c_object"
		fi
		;;
	esac
}

run_target() {
	local target="$1"
	local binary="$BUILD_DIR/ffi_suite-$target"
	echo
	echo "==================== target: $target ===================="
	case "$target" in
	arm64-glibc)
		[ "$HOST_ARCH" = arm64 ] || {
			echo "arm64-glibc execution requires a native arm64 host" >&2
			return 2
		}
		zig cc -target aarch64-linux-gnu.2.34 "${STRICT_CFLAGS[@]}" -I "$FFI_DIR" "$SUITE_SRC" \
			-L "$FFI_DIR" -l:libsingbox-arm64-glibc.so -lpthread -o "$binary" || return 1
		LD_LIBRARY_PATH="$FFI_DIR" FFI_SOAK_SECONDS="$SOAK" timeout "$RUN_TIMEOUT" "$binary"
		;;
	arm64-musl)
		[ "$HOST_ARCH" = arm64 ] || {
			echo "arm64-musl execution requires a native arm64 host" >&2
			return 2
		}
		need musl-gcc
		musl-gcc "${STRICT_CFLAGS[@]}" -mno-outline-atomics -I "$FFI_DIR" "$SUITE_SRC" \
			-L "$FFI_DIR" -l:libsingbox-arm64-musl.so -lpthread -o "$binary" || return 1
		timeout "$RUN_TIMEOUT" "$RUNTIME_DIR/alpine-aarch64/lib/ld-musl-aarch64.so.1" \
			--library-path "$FFI_DIR" "$binary"
		;;
	amd64-glibc)
		zig cc -target x86_64-linux-gnu.2.34 "${STRICT_CFLAGS[@]}" -I "$FFI_DIR" "$SUITE_SRC" \
			-L "$FFI_DIR" -l:libsingbox-amd64-glibc.so -lpthread -o "$binary" || return 1
		if [ "$HOST_ARCH" = amd64 ]; then
			LD_LIBRARY_PATH="$FFI_DIR" FFI_SOAK_SECONDS="$SOAK" timeout "$RUN_TIMEOUT" "$binary"
		else
			need qemu-x86_64-static
			timeout "$RUN_TIMEOUT" qemu-x86_64-static -L "$RUNTIME_DIR/glibc-amd64" \
				-E LD_LIBRARY_PATH="$FFI_DIR:$RUNTIME_DIR/glibc-amd64/usr/lib/x86_64-linux-gnu" \
				-E FFI_SOAK_SECONDS="$SOAK" "$binary"
		fi
		;;
	amd64-musl)
		if [ "$HOST_ARCH" = amd64 ]; then
			musl-gcc "${STRICT_CFLAGS[@]}" -I "$FFI_DIR" "$SUITE_SRC" \
				-L "$FFI_DIR" -l:libsingbox-amd64-musl.so -lpthread -o "$binary" || return 1
			timeout "$RUN_TIMEOUT" "$RUNTIME_DIR/alpine-x86_64/lib/ld-musl-x86_64.so.1" \
				--library-path "$FFI_DIR" "$binary"
		else
			need qemu-x86_64-static
			"$RUNTIME_DIR/x86_64-linux-musl-cross/bin/x86_64-linux-musl-gcc" \
				"${STRICT_CFLAGS[@]}" -I "$FFI_DIR" "$SUITE_SRC" \
				-L "$FFI_DIR" -l:libsingbox-amd64-musl.so -lpthread -o "$binary" || return 1
			timeout "$RUN_TIMEOUT" qemu-x86_64-static -E FFI_SOAK_SECONDS="$SOAK" \
				"$RUNTIME_DIR/alpine-x86_64/lib/ld-musl-x86_64.so.1" \
				--library-path "$FFI_DIR" "$binary"
		fi
		;;
	*)
		echo "unknown target: $target" >&2
		return 2
		;;
	esac
}

export FFI_SOAK_SECONDS="$SOAK"
targets=("$@")
if [ ${#targets[@]} -eq 0 ]; then
	targets=(arm64-glibc arm64-musl amd64-glibc amd64-musl)
fi
need zig
need readelf
need nm
need timeout
mkdir -p "$BUILD_DIR"
fetch_runtimes

for target in "${targets[@]}"; do
	log="$BUILD_DIR/$target.log"
	if validate_artifact "$target" >"$log" 2>&1 &&
		compile_header_fixtures "$target" >>"$log" 2>&1 &&
		run_target "$target" >>"$log" 2>&1; then
		checks=$(grep -c '^ok ' "$log")
		results[$target]="PASS ($checks checks)"
		pass=$((pass + 1))
	else
		results[$target]="FAIL (see $log)"
		fail=$((fail + 1))
	fi
	echo "-- $target: ${results[$target]}"
	grep -m 10 '^FAIL' "$log"
done

echo
echo "==================== summary ===================="
for target in "${targets[@]}"; do
	printf '%-14s %s\n' "$target" "${results[$target]}"
done
[ "$fail" -eq 0 ] || exit 1
