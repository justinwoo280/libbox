# Branch and tag model

There are two possible meanings for an "upstream branch". They should not be
mixed.

## Automation branch

Keep source history in the configured sing-box fork and keep the `main` branch
of this repository limited to automation and patches:

```text
libbox/main
  config/
  patches/
  scripts/
  .github/workflows/

sing-box fork/1.13.x
sing-box fork/v1.13.x tags
```

CI fetches a branch or tag into a temporary checkout and applies the patch
series without changing `main`.

## Release source branches

After the native release matrix passes, the release workflow creates a branch
named exactly like the libbox release tag, for example
`libbox-v1.13.11-mod.7-r1`. Its parent is the selected sing-box source tag and
its tree is the sing-box source with `patches/series` applied.

The branch does not contain the libbox automation files and does not contain
`go_musl_cshared.patch`. That patch is applied only to the build runner's
GOROOT.

Upstream `.github/workflows` files are also removed. They are executable
repository automation rather than sing-box runtime source, and the release
token deliberately has no permission to import workflow definitions.

## Current remote policy

The automation and release destination is `justinwoo280/libbox`. Current policy:

- CI publishes short-lived workflow artifacts;
- releases are manually triggered and immutable;
- release-tag branches contain the corresponding patched sing-box source;
- the GitHub Actions token only writes during the protected release job.

Because the source branch and GitHub Release tag share a name, use fully
qualified refs (`refs/heads/...` or `refs/tags/...`) in Git commands where the
name would otherwise be ambiguous.
