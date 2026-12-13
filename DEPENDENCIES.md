# Dependencies

- **JUCE 9.0.6** is pinned to `654bdbc7a9db0dae90849b44abe91f339e9f0768`. Place a clean checkout at `.deps/JUCE` or set the CMake cache variable `WFAW_JUCE_DIR` to that checkout. CMake verifies its exact commit. The VST3 SDK is part of this JUCE revision. [JUCE release](https://github.com/juce-framework/JUCE/releases/tag/9.0.6)
- **Airwindows ToTape8 and ToTape9** sources for the test oracle are included with upstream file IDs and the MIT license. [Pinned source inventory](third_party/airwindows/UPSTREAM.json)
- **pluginval v1.0.4** runs separately at strictness 5. The workflow verifies the official Windows archive's SHA-256 and exact size before extraction. [Upstream release](https://github.com/Tracktion/pluginval/releases/tag/v1.0.4)
- **Hosted qualification** uses the standard `windows-2022` image and the checked-in Windows x64 Release preset. The image supplies MSVC, the Windows SDK, CMake and Python. Image and toolchain details are captured per run.

## Protected references

`ci/references/` contains the exact Phase 5E core headers and build inputs from three earlier releases. Qualification verifies the complete frozen file inventories and SHA-256 digests before compiling the Phase 6, 7B.2B and Engineering 02A VST3 references with pinned JUCE. The resolver logs each rebuilt module digest alongside the original qualified module digest. The original archive digests are also recorded in [the reference inventory](ci/protected-references.json).

The workflow verifies the Phase 7D.2 protected engine and state paths against their frozen file list and SHA-256 digests. Phase 5E also remains an independent source comparison. The existing hosted audio, state transfer and lifecycle tests compare against the earlier builds using their existing criteria.
