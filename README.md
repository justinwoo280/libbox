# libbox automation

[![CI](https://github.com/justinwoo280/libbox/actions/workflows/ci.yml/badge.svg)](https://github.com/justinwoo280/libbox/actions/workflows/ci.yml)

This repository owns the automation around the sing-box `libbox` C ABI build.
It does not replace the sing-box source repository. Source code is checked out
into a temporary directory, a versioned patch series is applied, and the
resulting source tree is built and tested.

## Intended pipeline

1. Fetch the configured `1.13.x` source branch from the fork.
2. Fetch tags from the same source repository.
3. For a selected tag, check out a clean detached source tree.
4. Apply `patches/series` in order.
5. Apply the included musl c-shared fix to the active Go runtime.
6. Build the four `arm64/amd64 x glibc/musl` shared libraries.
7. Remove static/debug symbols from each `.so`.
8. Run the strict ABI, ELF, C/C++ header, lifecycle, data-plane, and soak tests.
9. For releases, create a release-tag branch containing the patched sing-box source.
10. Publish the libraries, header, and `SHA256SUMS` as workflow artifacts or a release.

The source repository, source ref, and output directory are configuration. No
credentials or personal remote URLs belong in this repository.

## Current configuration

The starting values are recorded in `config/source.env.example`:

- source fork: `https://github.com/justinwoo280/sing-box.git`
- source branch: `1.13.x`
- upstream reference: `https://github.com/SagerNet/sing-box.git`

The upstream URL is metadata for future change detection. The fork is the
build source until the release policy is finalized.

## Local use

Copy the example configuration and adjust paths as needed:

```sh
cp config/source.env.example config/source.env
./scripts/prepare-source.sh --ref 1.13.x --dir /tmp/libbox-source
./scripts/run-source-tests.sh --dir /tmp/libbox-source
```

Symbol stripping is enabled by default. Set `MINIFY_ARTIFACTS=0` to run against
unstripped libraries. UPX is disabled by default: `--android-shlib` works for
the native arm64 glibc target, but musl reaches the Go `.init_array`
constructor before the original text has been restored, and QEMU cannot
validate the amd64 glibc shared-library stub. `USE_UPX=1` is therefore an
experimental glibc-only mode that requires native testing on both architectures.

To test the existing local checkout without cloning it:

```sh
ALLOW_DIRTY_SOURCE=1 FFI_TARGETS=arm64-glibc FFI_SOAK_SECONDS=2 \
	./scripts/run-source-tests.sh --dir ../sing-box
```

The Python loader integration test starts the C ABI service and command
server/client, then sends an HTTP request to `example.com` through the mixed
inbound:

```sh
sudo -E ./scripts/test-python-loaders.sh --dir ../sing-box
```

It runs native glibc Python through the explicit glibc loader and creates an
architecture-matched Alpine 3.18 Python rootfs for the musl loader test.
The direct musl TLS limitation and startup preload solution are documented in
`docs/python-loader-test.md`.
Late musl `dlopen` is explicitly unsupported because Go requires initial-exec
TLS; use a link-time dependency or startup `LD_PRELOAD`.

The local FFI implementation and test fixtures are exported into the ordered
`patches/series`; remote workflows always apply that series to a clean source
checkout.
The Go runtime musl patch is separate from this series and is never included in
the patched sing-box release branch.
Upstream GitHub workflow definitions are omitted from release branches; only
the patched sing-box source, build files, and tests are published.

## Patch policy

Patch files are applied in the order listed by `patches/series`. Keep the
series small and separated by ownership, for example:

```text
0001-c-shared-ffi-core.patch
0002-c-shared-ffi-tests.patch
```

Each patch must apply with `git apply --3way --whitespace=error` to a clean
source tag. A patch that cannot apply is a failed build, not a warning.

## Repository boundaries

- `sing-box`: upstream source and product changes.
- `libbox`: patch series, source synchronization, CI, and release automation.
- `dist/`: generated local artifacts; never commit shared libraries.

GitHub Actions and release artifacts are owned by
`https://github.com/justinwoo280/libbox`. Patched sing-box source remains a
temporary build input and is not mirrored into this repository.

The branch tradeoff is documented in `docs/branch-model.md`. The recommended
model keeps this repository small and treats source tags as immutable inputs.
Measured size results and the UPX loader analysis are in
`docs/size-reduction.md`.

The native architecture matrix and manual immutable publishing procedure are
documented in `docs/release-process.md`.
