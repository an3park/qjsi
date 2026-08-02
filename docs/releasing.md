# Releasing

QJSI uses semantic version tags such as `v0.1.0`. The version constants in
`core/include/qjsi/qjsi.h`, the CMake project version, and
`qjsi_version_string()` must match before tagging.

1. Run the native and sanitizer test jobs.
2. Build the XCFramework and AAR from a clean recursive checkout.
3. Verify the XCFramework contains device and simulator slices.
4. Verify the AAR contains `arm64-v8a` and `x86_64` libraries.
5. Create and push the matching annotated tag.

The release workflow rebuilds both mobile artifacts, packages
`THIRD_PARTY_NOTICES.md` and the QuickJS-NG license, creates SHA-256 checksums,
and publishes the files to the GitHub release associated with the tag.
