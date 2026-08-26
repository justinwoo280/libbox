# CI and release process

## Continuous integration

`ci.yml` runs on pushes to `main`, pull requests, a daily schedule, and manual
dispatch. It calls the reusable native build matrix:

| Job | Runner | Artifacts tested |
| --- | --- | --- |
| arm64 native | `ubuntu-24.04-arm` | arm64 glibc and arm64 musl |
| amd64 native | `ubuntu-24.04` | amd64 glibc and amd64 musl |

Each architecture job performs the following gates:

1. clone the configured clean sing-box source ref;
2. apply the ordered patch series with whitespace errors enabled;
3. apply the musl c-shared patch idempotently to Go 1.25.14;
4. build only the two native architecture targets;
5. strip static/debug symbols;
6. run 271 C ABI checks for each libc target;
7. run Python glibc and Alpine loader tests with real external egress;
8. create deterministic glibc and musl target packages for that architecture.

Packages also contain source/build metadata, Go module build information, the
patch-set checksums, runtime loading notes, and the upstream license.

The daily run uses `1.13.x` and therefore serves as the patch-drift detector.

## Publishing

Publishing is intentionally manual. Use an immutable sing-box source tag and a
new release tag in this automation repository:

```sh
gh workflow run release.yml \
  -f source_ref=v1.13.11-mod.7 \
  -f release_tag=libbox-v1.13.11-mod.7-r1 \
  -f prerelease=true
```

After both native jobs pass, the workflow creates a branch whose name exactly
matches `release_tag`. The branch is based on the requested sing-box source tag
and contains the patched sing-box tree. It includes the Makefile, C ABI, libbox
lifecycle, and FFI test changes from `patches/series`.

The Go runtime patch is deliberately excluded from this branch. It remains in
the automation repository and is only applied to the build runner's GOROOT.
The workflow also removes the upstream `.github/workflows` directory: those
files are not runtime source and must not be imported as executable automation
into the libbox repository.

The release job then requires exactly four packages (`amd64-glibc`,
`amd64-musl`, `arm64-glibc`, and `arm64-musl`), creates a top-level
`SHA256SUMS`, emits GitHub build provenance attestations, and creates an
immutable GitHub Release. Each package contains one `.so`, `singbox.h`, internal
checksums, build metadata, module information, runtime notes, and the license.
The workflow fails if the requested release tag already exists. Re-running is
allowed only when an existing source branch has exactly the same Git tree.

Configure protection rules on the `release` GitHub Environment when approval
is required before publishing.
