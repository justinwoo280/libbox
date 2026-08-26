# Patch series

The current sing-box FFI work is exported as a reproducible two-part patch
series against `justinwoo280/sing-box@2f6e8f48` (`1.13.x`).

Current split:

1. `0001-c-shared-ffi-core.patch`: C ABI, lifecycle fixes, and target-aware build.
2. `0002-c-shared-ffi-tests.patch`: strict C and header fixtures.

`go_musl_cshared.patch` is not applied to the source checkout. The automation
applies it directly to the active GOROOT before building musl targets.

Update `series` whenever a patch is added. Do not copy a complete source tree
into this repository. The source branch or tag remains the base and the patch
series is the maintained delta. CI must fail if either patch no longer applies.
