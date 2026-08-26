# Python C FFI loader test

`scripts/test-python-loaders.sh` exercises the shared libraries through Python
`ctypes` on native arm64 and amd64 hosts. The fixture:

1. creates and starts a sing-box service with a mixed inbound;
2. starts the C ABI command server;
3. creates and connects a command client;
4. verifies connected and log callbacks;
5. sends an HTTP proxy request through the service to `example.com:80`.

The script requires root for its isolated Alpine chroot.

## Verified results

The explicit architecture-native glibc loader and Python complete the flow and return
`HTTP/1.1 200 OK`.

Late `dlopen` of a Go c-shared object is unsupported on musl. Go uses the
initial-exec TLS model, while musl fixes its static TLS layout during process
startup. A late load cannot safely allocate the required Go TLS state. Depending
on loader and runtime versions, this may be rejected explicitly, crash, or
deadlock during partial initialization.

Alpine 3.18 currently rejects a late `ctypes.CDLL` call with:

```text
initial-exec TLS resolves to dynamic definition
```

The test runs this unsupported probe in a separate process with a hard timeout
so a TLS initialization deadlock cannot hang CI. Loading the same library at
process startup with `LD_PRELOAD`, then opening the existing object through
`ctypes`, completes the command connection and real external request.

Therefore Python integration must use:

```sh
LD_PRELOAD=/path/libsingbox-arm64-musl.so \
SINGBOX_LIB=/path/libsingbox-arm64-musl.so \
python3 ffi_e2e.py --loader alpine-aarch64-preload
```

Late `dlopen` must not be used for musl. Link the library into the executable or
use startup `LD_PRELOAD`; glibc does not require preload.
