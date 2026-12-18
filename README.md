<div align="center">
  <img src="assets/fidelis-icon.png" alt="Fidelis Logo" width="112" height="112" />
  <h1>Fidelis</h1>
  <p><strong>Native C++23 + AVX2 + Vulkan 1.3 Compute Video Transparency, Banding &amp; Dirty-Lines Verification Suite</strong></p>
  <p>
    <a href="https://github.com/Giorgi-Apriashvili/Fidelis/actions/workflows/build.yml">
      <img src="https://github.com/Giorgi-Apriashvili/Fidelis/actions/workflows/build.yml/badge.svg" alt="Build &amp; Release" />
    </a>
    <a href="https://github.com/Giorgi-Apriashvili/Fidelis/releases/latest">
      <img src="https://img.shields.io/github/v/release/Giorgi-Apriashvili/Fidelis?include_prereleases" alt="Latest Release" />
    </a>
    <a href="LICENSE">
      <img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="License: MIT" />
    </a>
  </p>
</div>

**Fidelis** is a modular, 100% native in-tree **C++23 + AVX2 + Vulkan Compute** software suite designed for film &amp; Blu-ray video encoding workflows. It grades candidate encodes (`enc1.mkv`, `enc2.mkv`, `enc1.avs`, ...) against a reference source (`source.avs` or `source.mkv`) on a calibrated **`0.00 – 100.00` Transparency Scale**, detects luma/chroma/temporal banding (`fidelis band`) and `1–4 px` dirty border lines (`fidelis lines`) with AviSynth+ `ConditionalSelect` &amp; `ReplaceFramesSimple` repair exports, and ships with a native Windows Direct2D desktop workstation (`fidelis-gui.exe`).

Full definitions and scaling for every metric column (`Score`, `CVVDP`, `SSIMU2(M/P5)`, `Grain`, `Shad%`, `Peak`, `Band`), Content Profile weights, JSON fields, diagnostic thresholds, and CLI options are documented in the **[GitHub Wiki](https://github.com/Giorgi-Apriashvili/Fidelis/wiki)** (source in [`wiki/`](wiki/Home.md)).

<div align="center">
  <img src="assets/fidelis-preview.png" alt="Fidelis Workstation Preview" width="100%" />
</div>

---

## Installation (Windows 10/11 x64)

Download the latest release from **[GitHub Releases](https://github.com/Giorgi-Apriashvili/Fidelis/releases/latest)** (all binaries are verified against `SHA256SUMS.txt` using Windows CNG SHA-256):

- **Per-User Installer (`fidelis-<version>-windows-x64-setup.exe`)**: Installs `fidelis.exe`, `fidelis-gui.exe`, Start Menu shortcut, and bundled `vendor\` runtime fallbacks (`AviSynth+`, `FFMS2`, `ffmpeg`/`ffprobe`) to `%USERPROFILE%\programs\fidelis` with no admin rights required, adding `bin` to your user `PATH` (preserving `%VAR%` entries).
- **Full Portable Zip (`fidelis-<version>-windows-x64-full.zip`)**: Self-contained archive including `vendor\` fallback runtimes (`AviSynth+`, `FFMS2`, `ffmpeg`/`ffprobe`) for machines without those tools installed on `PATH`.
- **Slim Portable Zip (`fidelis-<version>-windows-x64.zip`)**: Minimal archive (`fidelis.exe` + `fidelis-gui.exe`) for systems that already have AviSynth+ x64, `FFMS2`, and `ffmpeg`/`ffprobe` installed.

### Built-In Self-Updater

Fidelis checks GitHub Releases and verifies every downloaded payload against `SHA256SUMS.txt` using Windows CNG SHA-256 before replacing any binary, refusing unverified or mismatched payloads and preserving any installed `vendor\` directory. Updates can be applied from the terminal (`fidelis update`) or directly inside `fidelis-gui.exe` via the top-right **`Check Update`** / **`Update to vX.Y.Z`** button (which verifies SHA-256, closes the app, runs the installer or portable swap, and reopens `fidelis-gui.exe`):

```powershell
# Check if a newer release is available without modifying anything
fidelis update --check

# Download, verify SHA-256, and upgrade in place (portable zip or silent Inno Setup upgrade)
fidelis update
```

---

## Key Capabilities

- **100% Native In-Tree Psychovisual Engine** (zero external metric libraries):
  1. **Spatio-Temporal `CvvdpAnalyzer` (`castleCSF` JOD)**: Physical luminance (`cd/m²`) + D65 white-balanced opponent color (`Ach`, `RG`, `YB`) + 4-frame sustained/transient temporal decomposition with phase-uncertain contrast masking. Catches keyframe/B-frame flicker pumping, chroma bleed, and dark-scene quantization.
  2. **6-Scale XYB `Ssimulacra2Analyzer`**: Linear-RGB downsampled 6-scale opsin XYB structural similarity with asymmetric ringing/blockiness vs. smoothing/detail-loss error maps (`L1` + `L4` norms).
  3. **Blu-ray 35mm `GrainTextureAnalyzer`**: Built for **grainy old 35mm Blu-ray film transfers** and **clean modern digital movies**. Evaluates 3-band Difference-of-Gaussians granularity retention, dark-shadow (`< 8%` linear luma) grain retention, `P5` worst-tile **bald-patch / SAO smearing** detection, consecutive-frame **sticky/frozen wallpaper grain** detection, and **anti-oversharpening** cheat penalties.
  4. **`ButteraugliAnalyzer` Localized Peak Guardrail**: Detects localized `16×16` worst-case defects (ruined credits/subtitles, localized macroblocking) hidden by full-frame averages.
  5. **Spatio-Chromatic & Temporal `BandingAnalyzer` (`fidelis band` + `fidelis check`)**: ITU-R BT.1886 Annex 1 physical-nit Barten CSF JND modeling across achromatic luma and mesopic `RG`/`BY` chroma channels, raw unblurred `4x4` cell bald-plateau topology (separating grain/dither directly at the pixel level), 4-direction 3-ribbon (`20x4 px`) edge-blocked staircase marching up to `192 px`, and shot-cut-aware GOP contour flicker detection. Runs standalone (blind 1-to-N or `--ref` differential) with frame-range exports for AviSynth `ReplaceFramesSimple` (`--ranges`) and built-in AviSynth+ `ConditionalReader` (`--conditionalreader`), and flags encoder-introduced banding inside `fidelis check`.
  6. **Spatio-Temporal `DirtyLinesAnalyzer` (`fidelis lines` / `fidelis borders`)**: Detects `1–4 px` dirty border rows/columns (dimmed soft-matte falloff, bright scaler overshoot/ringing halos, 4:2:0 chroma fringe, and dead/half-blanked scanlines) with per-shot letterbox/pillarbox `mod2` active crop detection (supporting variable-aspect IMAX switches), OLS 8-bit ramp protection, interior control-row specificity, and bidirectional within-shot temporal pinning. Generates global or multi-slot `ConditionalSelect` + `ConditionalReader` AviSynth+ repair scripts for `ContinuityFixer`, `BalanceBorders`, and `FillMargins`.
- **Native Windows Desktop Workstation (`fidelis-gui.exe` / `fidelis gui`)**:
  - 100% native Win32 + Direct2D / DirectWrite dark workstation UI (zero external GUI libraries, Per-Monitor DPI v2) with `Transparency Check`, `Banding & Deband Builder`, and `Dirty Lines` tabs.
  - Pre-check and post-check **Banding Category -> `ConditionalReader` (`Type int` / `Default 0`) slot mapper** (`Dark shadow luma`, `Midtone / sky luma`, `4:2:0 chroma`, `Temporal flicker`, `Subtle contouring` -> customizable `0, 1, 2, 3...` IDs + per-range overrides + clipboard `ConditionalSelect` `.avs` snippet generator), plus deduplicated `(L, T, R, B)` dirty-line repair slot mapping and filter preset switching (`ContinuityFixer` / `BalanceBorders` / `FillMargins`).
  - Built-in hardware-accelerated **Frame Inspector** supporting `Normal SDR`, `1:1 Source/Encode A-B` flicker toggle & split wipe, native high-bit-depth AviSynth+ `Histogram("luma")` 16x contour amplification, `16x16` Banding JND / Error Heatmap, and **`5: Edge Strips`** (simultaneous magnified nearest-neighbor `0..11 px` Top/Bottom/Left/Right border strips with pixel rulers and live edge `ΔJND` cursor probe).
- **Native AviSynth+ 3.7 (`.avs`) & Frame-Exact Container Support**:
  - Dynamically loads `avisynth.dll` (`C` ABI) directly, reading 8/10/12/14/16-bit planar YUV/RGB and AviSynth+ v8+ ITU-T H.273 frame properties (`_Matrix`, `_Transfer`, `_Primaries`, `_ColorRange`).
  - Opens `.mkv`/`.mp4` via `FFVideoSource` (`FFMS2`, reusing/caching `.ffindex` with automatic in-memory fallback on read-only paths), falling back to `L-SMASH` / `BestSource` (`cachemode=0`), `FFmpeg Stream`, and native `.y4m`.
- **Pre-Flight Alignment & Crop Checks**:
  - **Auto-Crop with Warning**: Automatically detects letterbox/pillarbox borders when comparing an uncropped source against a cropped encode, verifies spatial alignment (rejecting downscaled mismatches), applies zero-copy cropping, and logs a `[WARN]` notice.
  - **Frame-Sync Offset Detection**: Checks `±2` frame drift across random-access sources and warns/aligns automatically.
- **1-to-N Multi-Threaded CPU + Vulkan GPU Compute Pipeline**:
  - Decodes `source` once via double-buffered background async decoding and runs planar color conversion (`YUV/RGB -> LinearRGB + DKL + XYB`) plus all five psychovisual analyzers (`CVVDP`, 6-scale `SSIMULACRA2`, `GrainTexture`, mutual-masked `Butteraugli`, and spatio-chromatic `Banding`) entirely in `DEVICE_LOCAL` Vulkan 1.3 SPIR-V compute VRAM on a dedicated async-compute queue with `HOST_CACHED` staging buffers, minimizing CPU DDR5 memory traffic while preserving full multi-threaded AVX2 CPU fallback.
- **SDR Production Ready + HDR Hooks Wired**:
  - Full SDR BT.709/BT.601 BT.1886/sRGB support today, with `BT2020_NCL`, SMPTE ST.2084 `PQ_HDR10`, and ARIB STD-B67 `HLG` EOTF hooks already implemented and unit-tested.

---

## The `0.00 – 100.00` Fidelis Transparency Scale

Per-frame regime-adaptive scores are pooled inside ~1-second scene windows (`0.75 × Mean + 0.25 × P10` to catch intra-GOP B-frame dips) and across windows using `0.55 × HarmonicMean + 0.30 × P5 + 0.15 × P1`, with high-resolution upper-bound calibration across `82.00 – 100.00`:

| Score | Verdict Tier | Meaning |
| :--- | :--- | :--- |
| **`97.00 – 100.00`** | **Reference / Master** | Bit-exact or master-level parity; negligible measurable loss even under zoomed frame inspection. |
| **`93.00 – 96.99`** | **Archival Transparent** | Indistinguishable in 1:1 rapid A/B flicker toggle; film grain, dark shadows, and B-frames intact. |
| **`88.00 – 92.99`** | **Visually Transparent** | Indistinguishable in normal playback and standard 1:1 pause checks; tiny variance only under zoomed A/B toggle. |
| **`82.00 – 87.99`** | **Playback Transparent** | Transparent at normal playback speed; subtle grain or dark-shadow softening visible in 1:1 pause toggle. |
| **`70.00 – 81.99`** | **Near-Transparent** | Noticeable pause-inspection softening, localized bald patches, or subtle edge loss. |
| **`50.00 – 69.99`** | **Perceptible Loss** | Compression artifacts, shadow grain loss, or sticky temporal grain visible during playback. |
| **`0.00 – 49.99`** | **Degraded / Non-Transparent** | Obvious blocking, smearing, flicker pumping, or structural damage. |

---

## Build, Package & Release

Requires CMake 3.25+, Ninja, Clang 22 or MSVC (C++23), Windows SDK, and Vulkan SDK (`glslc`).

```powershell
cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure

# Build release artifacts (portable .zip + Inno Setup -setup.exe) into build/release/dist/
cmake --build --preset release --target dist
```

Tagging a release (`vX.Y.Z` matching `project(Fidelis VERSION X.Y.Z)` in `CMakeLists.txt`) triggers the GitHub Actions workflow to build and test both `msvc-release` and `clang-cl-release`, package the portable `.zip` and Inno Setup `-setup.exe`, generate `SHA256SUMS.txt`, and publish the GitHub Release automatically:

```powershell
git tag v1.1.1
git push origin main v1.1.1
```

---

## System Requirements

| Component | Minimum | Recommended |
| :--- | :--- | :--- |
| **OS** | Windows 10 (64-bit, 1809+) | Windows 11 (64-bit) |
| **CPU** | 64-bit x86 with **AVX2 + FMA** (Intel Haswell 2013+ / AMD Excavator 2015+) | 8+ cores / 16+ threads |
| **GPU** | Optional (automatically falls back to CPU AVX2); for GPU acceleration: **Vulkan 1.3** GPU with **2 GB VRAM** (1080p) / **4 GB VRAM** (4K) | Dedicated Vulkan 1.3 GPU with async compute & **6+ GB VRAM** |
| **RAM** | 8 GB (1080p) / 16 GB (4K or multi-encode) | 16–32 GB |
| **Runtime Tools** | None for `.y4m`; system **AviSynth+ 3.7+ (x64)** + `FFMS2` (`ffms2.dll`) and `ffmpeg`/`ffprobe` on `PATH` (installer & `-full.zip` bundle fallbacks under `vendor\`) | System AviSynth+ 3.7.3+ (x64) + `FFMS2` + `ffmpeg`/`ffprobe` on `PATH` |

### Hardware Fallbacks & Runtime Resolution
- **CPU Guard**: Both `fidelis.exe` and `fidelis-gui.exe` check `AVX2 + FMA` via baseline non-AVX2 `CPUID` before initialization. Unsupported CPUs exit cleanly with code `3` (printing an error on `stderr` or showing an error dialog in GUI mode) instead of crashing with an illegal-instruction exception.
- **Vulkan 1.3 & Adaptive VRAM Scaling**: `--backend auto` requires a hardware Vulkan 1.3 compute GPU (skipping software/CPU adapters such as WARP, Lavapipe, or SwiftShader so native CPU AVX2 runs instead). On VRAM-constrained GPUs, batch size automatically steps down (`8 -> 4 -> 2 -> 1`) with a `[WARN]` notice and zero speed impact on high-VRAM GPUs; if even `batch = 1` does not fit, `auto` falls back cleanly to CPU AVX2. Mid-run `VK_ERROR_DEVICE_LOST` / TDR timeouts report a specific diagnostic.
- **Bundled `vendor\` Fallback**: Fidelis always checks system-installed `AviSynth.dll` (preserving your `plugins64+`), autoloaded `FFVideoSource`, and `ffmpeg`/`ffprobe` on `PATH` **first**, falling back to `<install_dir>\bin\vendor\` (`avisynth\`, `ffms2\`, `ffmpeg\`) only when missing. Standard `fidelis update` downloads remain slim (~1.5 MB) and preserve any installed `vendor\` directory.

---

## CLI Usage

```powershell
# Compare multiple MKV encodes against a pre-cropped AviSynth+ source script (saving both JSON and human log)
fidelis check source.avs enc1.mkv enc2.mkv enc3.mkv --json report.json --log

# Compare AviSynth+ encode scripts directly
fidelis check source.avs enc1.avs enc2.avs

# Compare an uncropped source MKV against cropped encodes (auto-crops with [WARN])
fidelis check source.mkv enc1.mkv enc2.mkv

# Rapid sample check (every 10th frame, first 200 samples)
fidelis check source.avs enc1.mkv enc2.mkv --every 10 --frames 200

# Detect banded scenes in a Blu-ray source or deband script and export ReplaceFramesSimple / ConditionalReader ranges
fidelis band source.avs --ranges ranges.txt --conditionalreader --log --json band.json

# Isolate encoder-introduced banding against a source with per-frame CSV trace
fidelis band enc1.mkv enc2.mkv --ref source.avs --ranges intro_ranges/ --trace trace.csv

# Detect 1-4 px dirty border lines (auto-detecting letterbox Crop) and export ContinuityFixer / ConditionalReader ranges
fidelis lines source.mkv --conditionalreader --ranges lines_ranges.txt --log --json lines.json

# Verify a ContinuityFixer / BalanceBorders repair script on pre-cropped input
fidelis lines raw.avs fixed.avs --no-autocrop --preset balance

# Inspect metadata, color properties, and detected film grain regime
fidelis info source.avs

# Launch the native Windows desktop workstation GUI (optionally pre-loading files)
fidelis gui source.avs
```

### CLI Options
- `--json <file>` — Export ranked scores, sub-metrics, warnings, and worst-scene timestamps (`HH:MM:SS.mmm`) to JSON.
- `--log [file]` — Write the human-readable report to `<source>_fidelis_check.log` in the source directory (or to `<file>` / `<dir>` when specified); appends if the log file already exists.
- `--backend <auto|vulkan|cpu>` — Select GPU Vulkan compute or pure CPU AVX2 (default: `auto`).
- `--decoder <auto|avs|ffmpeg|y4m>` — Select container decoding backend (default: `auto`).
- `--start <frame>` / `--frames <count>` / `--every <stride>` — Frame window and sampling stride.
- `--threads <N>` — Worker thread count (default: `0` = all hardware CPU threads).
- `--crop <x:y:w:h>` — Manual source crop override (default: automatic border detection).
- `--nits <float>` — SDR studio reference peak white luminance in `cd/m²` (default: `100.0`).
- `--no-progress` — Disable interactive single-line progress bar.

---

## Modular Architecture (Ready for GUI & Future Analyzers)

```text
libs/
├── fidelis-core/     # 64-byte SIMD PlanarFrame, zero-copy CropRect subviews, VideoMetadata
├── fidelis-color/    # AVX2 YUV->Linear RGB (SDR + PQ/HLG hooks), XYB opsin, D65 DKL nits
├── fidelis-io/       # Dynamic AviSynth+ C-API loader, Y4M/FFmpeg readers, preflight auto-crop/sync
├── fidelis-metrics/  # GaussianPyramid, Ssimulacra2, GrainTexture, Cvvdp (JOD), Butteraugli, Banding, DirtyLines
├── fidelis-compute/  # Headless Vulkan 1.3 compute engine + embedded SPIR-V shaders
└── fidelis-grading/  # 1-to-N single-pass pipeline, 0-100 calibration, worst-scene, banding & dirty-line diagnosis
apps/
├── fidelis-cli/      # Terminal CLI (`fidelis check` / `band` / `lines` / `info` / `gui` / `update`) + JSON, log, ranges & CSV exporters
└── fidelis-gui/      # Native Win32 + Direct2D / DirectWrite desktop workstation (`fidelis-gui.exe`) + Frame Inspector & Edge Strips
tests/                # Parallel unit, Vulkan GPU parity, live AviSynth+, headless Direct2D GUI, and CLI E2E suites
```

Future modules—such as **Ringing/Haloing Analysis**—build directly on `libfidelis` (`fidelis-io` random-access frames + `fidelis-metrics` + `fidelis-grading`) without modifying core pipelines.
