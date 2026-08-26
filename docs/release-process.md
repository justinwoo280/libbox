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
8. create a deterministic architecture package and checksum.

Packages also contain source/build metadata, Go module build information, the
patch-set checksums, runtime loading notes, and the upstream license.

The daily run uses `1.13.x` and therefore serves as the patch-drift detector.

## Publishing

Publishing is intentionally manual. Use an immutable source tag or commit and
a new release tag in this automation repository:

```sh
gh workflow run release.yml \
  -f source_ref=2f6e8f48befcf5fa1c1db7200ca39733740f990f \
  -f release_tag=libbox-v1.13.11-mod.7-r1 \
  -f prerelease=true
```

The release job only runs after both native jobs pass. It downloads exactly two
architecture packages, verifies their individual checksums, creates a top-level
`SHA256SUMS`, emits GitHub build provenance attestations, and creates an
immutable GitHub Release. It fails if the requested release tag already exists.

Configure protection rules on the `release` GitHub Environment when approval
is required before publishing.
