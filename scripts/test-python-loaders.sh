#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1091
source "$SCRIPT_DIR/common.sh"
parse_dir_args "$@"

fixture="$ROOT/tests/python/ffi_e2e.py"
alpine_version="${ALPINE_VERSION:-3.18.12}"

case "$(uname -m)" in
aarch64)
	go_arch=arm64
	alpine_arch=aarch64
	glibc_loader=/lib/ld-linux-aarch64.so.1
	musl_loader=/lib/ld-musl-aarch64.so.1
	;;
x86_64)
	go_arch=amd64
	alpine_arch=x86_64
	glibc_loader=/lib64/ld-linux-x86-64.so.2
	musl_loader=/lib/ld-musl-x86_64.so.1
	;;
*) die "unsupported host architecture: $(uname -m)" ;;
esac

glibc_library="$SOURCE_DIR/dist/ffi/libsingbox-$go_arch-glibc.so"
musl_library="$SOURCE_DIR/dist/ffi/libsingbox-$go_arch-musl.so"
runtime_root="$SOURCE_DIR/dist/ffi-test-runtime/alpine-python-$alpine_arch"
alpine_archive="alpine-minirootfs-$alpine_version-$alpine_arch.tar.gz"
alpine_url="https://dl-cdn.alpinelinux.org/alpine/v3.18/releases/$alpine_arch/$alpine_archive"

[[ -f "$fixture" ]] || die "Python FFI fixture not found: $fixture"
[[ -f "$glibc_library" ]] || die "glibc library not found: $glibc_library"
[[ -f "$musl_library" ]] || die "musl library not found: $musl_library"
[[ "$EUID" -eq 0 ]] || die "root is required for the Alpine chroot loader test"
command -v chroot >/dev/null 2>&1 || die "chroot is required"
command -v curl >/dev/null 2>&1 || die "curl is required"
command -v timeout >/dev/null 2>&1 || die "timeout is required"

python="$(command -v python3)"
[[ -x "$glibc_loader" ]] || die "glibc loader not found: $glibc_loader"

echo "==> glibc loader + Python ctypes"
SINGBOX_LIB="$glibc_library" "$glibc_loader" "$python" "$fixture" --loader "glibc-$go_arch"

if [[ ! -x "$runtime_root/usr/bin/python3" ]]; then
	mkdir -p "$runtime_root"
	curl -fsSL "$alpine_url" | tar -xz -C "$runtime_root"
	cp /etc/resolv.conf "$runtime_root/etc/resolv.conf"
	chroot "$runtime_root" /sbin/apk add --no-cache python3
fi

mkdir -p "$runtime_root/opt/libbox"
cp "$fixture" "$runtime_root/opt/libbox/ffi_e2e.py"
cp "$musl_library" "$runtime_root/opt/libbox/libsingbox.so"

echo "==> Alpine loader + direct Python ctypes (expected TLS limitation)"
direct_log="$SOURCE_DIR/dist/ffi-test-build/python-alpine-direct.log"
mkdir -p "$(dirname "$direct_log")"
set +e
timeout 20 chroot "$runtime_root" /bin/sh -c \
	"SINGBOX_LIB=/opt/libbox/libsingbox.so $musl_loader /usr/bin/python3 /opt/libbox/ffi_e2e.py --loader alpine-$go_arch-direct" \
	>"$direct_log" 2>&1
direct_status=$?
set -e
if [[ "$direct_status" -eq 0 ]]; then
	echo "direct musl ctypes load succeeded"
elif grep -q 'initial-exec TLS resolves to dynamic definition' "$direct_log"; then
	echo "direct musl ctypes load hit the expected initial-exec TLS limitation"
elif [[ "$direct_status" -eq 124 ]]; then
	echo "direct musl ctypes load timed out in the known Go/musl TLS deadlock path"
else
	cat "$direct_log"
	die "direct musl ctypes load failed for an unexpected reason (status $direct_status)"
fi

echo "==> Alpine loader + startup preload + Python ctypes"
chroot "$runtime_root" /bin/sh -c \
	"LD_PRELOAD=/opt/libbox/libsingbox.so SINGBOX_LIB=/opt/libbox/libsingbox.so $musl_loader /usr/bin/python3 /opt/libbox/ffi_e2e.py --loader alpine-$go_arch-preload"
