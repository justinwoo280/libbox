# Shared library size reduction

The release-safe optimization is ELF symbol stripping:

| Target | Unstripped | Stripped | Reduction |
| --- | ---: | ---: | ---: |
| amd64 glibc | 77,196,536 | 67,376,072 | 12.7% |
| amd64 musl | 77,192,072 | 67,375,016 | 12.7% |
| arm64 glibc | 73,185,272 | 63,366,024 | 13.4% |
| arm64 musl | 73,180,768 | 63,364,904 | 13.4% |

`zig objcopy --strip-all` preserves the 22 public `singbox_*` dynamic symbols.
All four stripped targets pass the 271-check FFI suite.

## UPX status

UPX `--android-shlib` reduces the glibc files further, to about 47.2 MB on
amd64 and 45.0 MB on arm64. Native arm64 glibc passes the complete suite.

It is not safe for musl. GDB shows musl raising `SIGILL` at the exact virtual
address of `_rt0_arm64_linux_lib`; the bytes at that address are still packed
data. The loader has reached the Go `.init_array` constructor before UPX has
restored the original executable segment. This occurs before the Go runtime or
the musl c-shared argv guard can execute.

The amd64 glibc packed library also cannot be validated through qemu-user: it
raises `SIGTRAP` even with an explicit complete glibc loader. A normal UPX
packed amd64 executable works under the same qemu/sysroot, so the failure is
specific to the packed shared-library path. Native amd64 validation is required
before publishing an amd64 glibc UPX flavor.

Consequently:

- stripping is enabled by default for every release target;
- UPX is disabled by default;
- experimental UPX mode skips musl and requires native glibc testing.
