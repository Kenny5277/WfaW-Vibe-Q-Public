# WfaW Vibe Q

WfaW Vibe Q is a Windows x64 VST3 parametric and dynamic EQ. The separately identified Saturation Candidates build adds frequency-selective saturation and a development-only interface lab.

## Build and qualify

Use Visual Studio 2022 with the C++ desktop workload, CMake 3.22 or later, Git, and Python 3.10 or later for the test suite. Set up the pinned dependency as described in [Dependencies](DEPENDENCIES.md), then run:

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64 --parallel 3
ctest --preset windows-x64
```

The [Windows qualification workflow](.github/workflows/phase7d3.yml) specifies the production and diagnostic build flags, protected comparisons, VST3 checks, and packaging checks. The default commands above build the production configuration. The repository owner manually dispatches qualification on protected main or the protected codex/phase-8e review branch. Review dispatch requires the full approved SHA, free storage confirmation and reference review disabled.

## Native Design Lab

The Windows diagnostic enables `WFAW_DESIGN_LAB` for the separate Saturation Candidates target. The option defaults to off and the production target excludes it.

Open **Design Lab** in the shared header and scroll through the appearance controls. Both pages use the same profile. The editor widens if screen space permits. A narrow editor shows the lab over the right side, with a close button at the top. **Copy Design Settings** exports a versioned JSON profile to the clipboard. **Import Design Settings** accepts complete version 1 and 2 profiles and rejects unknown versions and out-of-range values. **Reset to Renaissance Defaults** restores the starting values. The last edited profile is stored as a per-user cosmetic preference and applies when opening a new editor. Other open editors keep their current profiles.

Version 2 saves appearance in visual-v2.json within the slot and leaves visual-v1.json intact. Import a complete v1 profile through the clipboard to restore its 34 values. Dynamics height, band fill opacity, cloud falloff and selected node size then use Renaissance defaults. These preferences stay outside plug-in state.

## Phase 8E diagnostic behavior

Choose EQ or SAT by clicking the letters. Each power icon controls its own section. Output, global bypass and all six oversampling factors remain available on either page. The underlined factor is requested and the caption reports the effective rate.

Click a numbered tile to toggle processing. Select a band or region separately via its panel or graph node. In EQ, DYN toggles dynamics for a Bell or shelf. Cuts retain stored settings and allow an existing dynamics flag to be cleared. Use the divider caret to edit a single selected band. Collapsing the strip leaves processing and Learn running. The headphones arm audition while holding a node.

In SAT, the five circles select Tape 8, Tape 9, Tanh, RECT and FUZZ in order. Hover for names. The cloud depicts approximate filter influence on the input. Mix, selection and a Q-dependent contrast curve affect its intensity. The bright ribbon spans the extraction filter's half-power band. Neither display measures generated harmonics. Global processes stereo across the full spectrum.

Choose Tape 8, Tape 9, Tanh, RECT or FUZZ on Global or a region. The selected processor remains editable with the panels collapsed. Global also has a menu for model names. The Advanced menu also offers the historical models. A fresh instance starts with the existing optimized Tape option. Explicit saved architectures, presets and legacy defaults retain their meaning.

RECT uses fixed 2× input gain and averages the clipped odd and rectified even curves over each input interval. Drive maps −36, −12, +12 and +30 dB to blend 0, .233, .466 and .7, linearly between points. The odd clipping residual fades in over the first 24 dB. The even multiplier is m/(1−m) with the fixed gain removed. FUZZ uses linear gain 10^(Drive/20) before asymmetric clipping at −.35 and 1, 30 Hz AC coupling, gain four and clipping at −1 and .7. Both polarities run independently. Makeup divides by four times gain, with the difference faded in from −36 to −20 dB. Start low on loud material. Both models high-pass only the even component at half the effective region centre, or at 60 Hz for Global RECT and 35 Hz for Global FUZZ.

Each model subtracts its linear companion with matching interval averaging and, for FUZZ, matching AC coupling. The resulting difference uses the existing resampler, routing, Mix and delayed dry path. Host latency stays at 138 samples. The nonlinear component retains frequency-dependent phase and level. Oversampling changes during processing. One spare branch warms for 512 samples and crossfades over 5 ms per affected region. Requests during a sweep coalesce to the latest selection. The header shows ... during mixed rates. If the host suspends callbacks while stopped, the requested factor stays queued until audio processing resumes. Compare 4× first, then 2× for low bands or 8× and 16× for aggressive or high-frequency material. Check the actual workload and noise before settling on a factor.

The original model IDs 0–8 and WSAT v1–v4 import remain supported. RECT and FUZZ use IDs 9 and 10 and clipboard names `rect` and `fuzz`. Selecting either, even on an inactive stage, requires WSAT v5. To exchange with 7D.5, save a separate copy with only original modes in all nine slots. 7D.5 rejects v5 and unknown clipboard names.

### Engineering evidence

The Windows suite requires 61 tests. The live-switch test compares all 30 directed changes with frozen 7E.2 signals, checks latency and allocations, and reports nine-branch callback timings. The switching.csv report separates 144 normal workload comparisons from 16 stress cases. Each row measures both frozen B endpoints, both live endpoints and switching. The switching P95 delta uses the slower live endpoint. A switch-only flag means only the transition missed a deadline. Hosted tests keep the fixed-factor lifecycle comparison and check active restoration separately. The test-only settled Tanh cache has no effect on the plug-in. The frozen A copies in `ci/references/7D.5` supply original protected bytes and the baseline bank. The 7E.2 sources in ci/references/7E.2 preserve B verification beneath the current digest checks. Changes require independent review.

The timing files contain rotating, paired 128-frame callbacks, 48 warm-up blocks and 80 measurements per path. Signal 0 is sustained, 1 is silence and 2 is a tail. Incremental medians subtract the corresponding empty-bank median per instance, using B for the rate-aware variant. A and cache comparisons require exact bytes for incumbent settings. The existing Tape approximation check is separate.

The quality CSV uses coherent 4096-frame windows after 8192 frames plus alignment. Signal indices 0–5 indicate tone, pair, chord, burst, pluck and amplitude modulation. Amplitudes are in dBFS, phase in radians. Harmonic and off-harmonic columns apply to single tones only. Folded energy can coincide with wanted bins. Errors against 32× include changes in character. Rows with 16× versus 32× RMS above −100 dBFS are marked unresolved. No factor is certified alias-free.

## Windows diagnostic packages and source

Phase 8E targets WfaW Vibe Q B. Subsequent development builds alternate A and B via `WFAW_DEVELOPMENT_SLOT` with matching workflow identity checks. Each slot has separate visual preferences. Reset restores Renaissance. Sessions recall whichever build occupies the slot, so keep the exact archives for comparison and use production for durable sessions.

After qualification, open the successful Actions run and download the Phase 8E package from **Artifacts**. Extract the package and then its diagnostic ZIP. To install, copy the complete `.vst3` bundle into the Windows VST3 directory used by your host, then rescan plug-ins. Build metadata and qualification status are specific to the run.

The run summary and the package's `SOURCE.txt` link to the exact public project revision and pinned JUCE source archives under AGPLv3 §6(d), at no charge. The project revision contains the build presets, qualification recipes and frozen source used for any separately packaged reference builds. To reproduce the visible build revision, check out that exact project commit in Git before configuring. The source instructions and license notices are also in the diagnostic bundle under `Contents/Resources/Notices`.

## License

WfaW Vibe Q project code is licensed under [GNU AGPL version 3](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for the applicable upstream terms.
