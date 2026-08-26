# Branch and tag model

There are two possible meanings for an "upstream branch". They should not be
mixed.

## Recommended model: automation repository stays small

Keep source history in the configured sing-box fork and keep this repository
limited to automation and patches:

```text
libbox/main
  config/
  patches/
  scripts/
  .github/workflows/

sing-box fork/1.13.x
sing-box fork/v1.13.x tags
```

The workflow fetches a branch or tag into a temporary checkout, applies the
patch series, and publishes artifacts. A successful build can be named with
the source tag and patch revision without copying source history into libbox.

This is the default used by the local scripts.

## Alternative model: source mirror branches

If downstream consumers require a browsable patched source branch, a workflow
can create a branch such as `build/v1.13.11-mod.7` in a dedicated downstream
source repository. That branch contains the source snapshot plus applied
patches. It should not be created in this automation repository because it
would turn libbox into a second source mirror and make reviews noisy.

## Current remote policy

The automation and release destination is `justinwoo280/libbox`. Current policy:

- CI publishes short-lived workflow artifacts;
- releases are manually triggered and immutable;
- patched source branches are not created;
- the GitHub Actions token only writes during the protected release job.

If a browsable downstream source branch becomes necessary, create it in a
dedicated source repository rather than mixing source history into this one.
