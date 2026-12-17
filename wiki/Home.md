# Fidelis Wiki

Technical reference for **Fidelis**, a native C++23 + AVX2 + Vulkan Compute video encoding verification suite.

Each tool in the Fidelis suite has its own reference pages documenting output columns, metrics, mathematical scaling, diagnostic thresholds, and CLI usage.

## Tools

### `fidelis` CLI

- **[Fidelis Check — Metrics, Terms & Scaling](Fidelis-Check-Metrics-and-Scaling)**  
  Definitions, native scales, calibration curves, Content Profile (`GrainRegime`) weights, temporal window pooling, JSON schema fields, and `Worst Scene Windows` diagnostic thresholds for `Score`, `Verdict Tier`, `CVVDP`, `SSIMU2(M/P5)`, `Grain`, `Shad%`, `Peak`, and `Band`.
- **[Fidelis Band — Detection, Metrics & Scaling](Fidelis-Band-Detection-and-Scaling)**  
  Blind and reference-differential banding analysis (`fidelis band`), ITU-R BT.1886 Barten CSF 3-ribbon (`20x4 px`) edge-blocked bald-terrace staircase model, raw pixel dither/grain separation, temporal contour flicker, contiguous `[range][severity]` segmentation, AviSynth `ReplaceFramesSimple` (`--ranges`) and `ConditionalReader` (`--conditionalreader`) exports, and `--trace` CSV / `--json` schemas.
- **[Fidelis Dirty Lines — Detection, Metrics & Repair](Fidelis-Dirty-Lines-Detection-and-Repair)**  
  Spatio-temporal active-border analysis (`fidelis lines` / `fidelis borders`), per-shot letterbox/pillarbox `mod2` active crop detection (including variable-aspect IMAX switches), `d = 0..3 px` dimmed/overshoot/4:2:0-chroma/dead-scanline classification, `ContinuityFixer` / `BalanceBorders` / `FillMargins` repair presets, deduplicated `ConditionalSelect` slot exports, and `0–100` Border Cleanliness scaling.
- **[CLI Reference & Workflows](CLI-Reference-and-Workflows)**  
  Commands (`fidelis check`, `fidelis band`, `fidelis lines`, `fidelis info`, `fidelis gui`, `fidelis update`), options (`--json`, `--log`, `--ref`, `--threshold`, `--no-autocrop`, `--preset`, `--ranges`, `--conditionalreader`, `--cr-bool`, `--trace`, `--backend`, `--decoder`, `--crop`, `--nits`, sampling), pre-flight auto-crop and frame-sync checks, and exit codes.

### `fidelis-gui` Desktop Workstation

- **[Fidelis GUI Workstation](Fidelis-GUI-Workstation)**  
  Native Windows Direct2D / DirectWrite desktop workstation (`fidelis-gui.exe`) with `Transparency Check`, `Banding & Deband Builder`, and `Dirty Lines` tabs, `ConditionalReader` (`Type int` / `Default 0`) slot mapping for AviSynth+ `ConditionalSelect`, scrubbable timelines, and built-in Frame Inspector (`Normal SDR`, `1:1 A/B` toggle & split wipe, `Histogram("luma")` 16x contour view, `JND Heatmap`, and `5: Edge Strips` magnified 4-border inspector).

## Reading a `fidelis check` Summary Line

```text
Rank Encode                      Score  Verdict Tier                   CVVDP SSIMU2(M/P5)  Grain  Shad%   Peak  Band
-----------------------------------------------------------------------------------------------------------------
#1   z0.mkv                      91.85  Visually Transparent           9.842  92.6/89.3    94.8  97.2%   0.25  0.04
```

- **Higher is better**: `Score` (`0–100`), `CVVDP` (`0–10 JOD`), `SSIMU2(M/P5)` (`<= 100`), `Grain` (`0–100`).
- **Target `100.0%`**: `Shad%` (below `100%` means shadow grain loss; above `102%` indicates added shadow noise or sharpening).
- **Lower is better**: `Peak` (`0.00` is identical; higher values indicate stronger localized perceptual defects) and `Band` (`0.00` is zero encoder-introduced banding in JND units).

## System Requirements & Hardware Fallbacks

- **OS & CPU**: Windows 10/11 (64-bit) with an **AVX2 + FMA** x86-64 CPU (CPUs lacking AVX2/FMA exit cleanly with code `3` and an explicit error message/dialog before entering SIMD code).
- **GPU (Optional)**: Hardware **Vulkan 1.3** compute GPU (`2 GB` minimum / `6+ GB` recommended VRAM). In `--backend auto`, software Vulkan adapters (WARP, Lavapipe, SwiftShader) are skipped in favor of native CPU AVX2, low-VRAM GPUs adaptively step batch size down (`8 -> 4 -> 2 -> 1`) with no penalty on high-VRAM GPUs, and out-of-VRAM streams fall back automatically to CPU AVX2.
- **Runtime Tools**: System-installed AviSynth+ (`System32\AviSynth.dll` / `plugins64+`) and `ffmpeg`/`ffprobe` on `PATH` are always checked **first**; installer and `-full.zip` builds include fallback copies under `<exe_dir>\vendor\` (`avisynth\`, `ffms2\`, `ffmpeg\`) used only when not installed on the system.

## Maintainer Note

The source files for this wiki live in [`wiki/`](https://github.com/Giorgi-Apriashvili/Fidelis/tree/main/wiki) on `main` and are synchronized to the GitHub Wiki automatically via `.github/workflows/wiki.yml`. Whenever a tool, metric, threshold, CLI option, or JSON field is added or changed, update the corresponding `wiki/*.md` pages in the same feature change.
