# WfaW Vibe Q

WfaW Vibe Q is a Windows x64 VST3 parametric and dynamic EQ. The separately identified Saturation Candidates build adds frequency-selective saturation and a development-only interface lab.

## Build and qualify

Use Visual Studio 2022 with the C++ desktop workload, CMake 3.22 or later, Git, and Python 3.10 or later for the test suite. Set up the pinned dependency as described in [Dependencies](DEPENDENCIES.md), then run:

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64 --parallel 3
ctest --preset windows-x64
```

The [Windows qualification workflow](.github/workflows/phase7d3.yml) specifies the production and diagnostic build flags, protected comparisons, VST3 checks, and packaging checks. The default commands above build the production configuration. The diagnostic qualification requires a manual run by the repository owner against the protected default branch.

## Native Design Lab

The Windows diagnostic enables `WFAW_DESIGN_LAB` for the separate Saturation Candidates target. The option defaults to off and the production target excludes it.

Open **Design Lab** in the shared header and scroll through the appearance controls. Both pages use the same profile. The editor widens if screen space permits. A narrow editor shows the lab over the right side, with a close button at the top. **Copy Design Settings** exports a versioned JSON profile to the clipboard. **Import Design Settings** accepts complete version 1 profiles and rejects unknown versions and out-of-range values. **Reset to 7D.3 Defaults** restores the starting values. The last edited profile is stored as a per-user cosmetic preference and applies when opening a new editor. Other open editors keep their current profiles.

## Windows diagnostic packages and source

Phase 7D.5 targets WfaW Vibe Q A. Subsequent development builds alternate A and B via `WFAW_DEVELOPMENT_SLOT` with matching workflow identity checks. Each slot has separate visual preferences and starts with Profile 03. Reset restores the 7D.3 layout. Sessions recall whichever build occupies the slot, so keep the exact archives for comparison and use production for durable sessions.

After qualification, open the successful Actions run and download the Phase 7D.5 package from **Artifacts**. Extract the package and then its diagnostic ZIP. To install, copy the complete `.vst3` bundle into the Windows VST3 directory used by your host, then rescan plug-ins. Build metadata and qualification status are specific to the run.

The run summary and the package's `SOURCE.txt` link to the exact public project revision and pinned JUCE source archives under AGPLv3 §6(d), at no charge. The project revision contains the build presets, qualification recipes and frozen source used for any separately packaged reference builds. To reproduce the visible build revision, check out that exact project commit in Git before configuring. The source instructions and license notices are also in the diagnostic bundle under `Contents/Resources/Notices`.

## License

WfaW Vibe Q project code is licensed under [GNU AGPL version 3](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for the applicable upstream terms.
