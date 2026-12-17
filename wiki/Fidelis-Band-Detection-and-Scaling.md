# Fidelis Band — Detection, Metrics & Scaling

Technical reference for `fidelis band`, its spatio-chromatic and temporal banding model, score calibration, contiguous frame-range detection, and export formats.

## Example Output

```text
=====================================================================================
Fidelis v0.1.0 | Mode: Banding Analysis (Blind, 2 inputs)
Compute: Vulkan (NVIDIA GeForce RTX 4090) + AVX2 (32T) | Threshold: 1.00 JND | Evaluated: 3600 frames
Date: 2026-12-16 23:55:00
=====================================================================================

Rank Input                     Score  Verdict Tier            Sev(M/P95)  Peak Luma/Chroma  Area% Ranges
--------------------------------------------------------------------------------------------------------
#1   debanded.avs              97.20  Clean / Imperceptible    0.21/0.54  0.76   0.19/0.06   0.2%      0
#2   source.avs                76.80  Moderate Banding         1.45/3.80  4.92   1.38/0.41   9.4%      2

Detected Banded Frame Ranges (Threshold >= 1.00 JND):
  debanded.avs: none (0 banded ranges detected)
  source.avs (2 ranges, 216 / 3600 frames = 6.0%)
    Frames        Start-End Time              Len  MeanSev  PeakSev  Area%  Diagnosis
    ----------------------------------------------------------------------------------------------------
    120-239       00:00:05.005-00:00:09.968   120     3.40     4.92  18.2%  Dark shadow luma banding
    840-935       00:00:35.035-00:00:38.997    96     2.55     3.75  14.0%  4:2:0 chroma gradient banding

Worst Banded Scene Windows:
  source.avs
    [00:00:06.006 | frames   144-167  ] score  64.50 | sev  4.25 - Dark shadow luma banding
```

---

## Operating Modes

- **Blind (No-Reference)**: `fidelis band <input1> [input2 ...]` measures absolute perceptible banding in each video or AviSynth+ script without requiring a clean reference. Use this mode to locate baked-in Blu-ray source banding or compare debanding filter scripts (`source.avs` vs `debanded.avs`).
- **Reference-Differential (`--ref <source>`)**: `fidelis band --ref <source> <enc1> [enc2 ...]` runs pre-flight crop and frame-sync alignment against `<source>`, computes tile-level banding on both source and encode, and measures positive tile-wise excess `max(0, B_enc - B_src)`. Inherited source contours are not blamed on the encode; newly introduced quantization or grain-stripping contours are isolated as `Intro(M/P95)` and tagged `[Introduced]` in detected ranges.

---

## Summary Table Columns

| Column | JSON Key(s) | Native Range | Clean Value | Direction |
| :--- | :--- | :--- | :--- | :--- |
| `Rank` | `rank` | `1..N` | `#1` | Sorted by `Score` descending |
| `Input` | `input` | Filename | — | Truncated at 22–24 chars |
| `Score` | `banding_score` | `0.00 – 100.00` | `100.00` | Higher is better |
| `Verdict Tier` | `tier` | 6 tiers | `Clean / Imperceptible` | Derived from `Score` |
| `Sev(M/P95)` | `severity_mean_jnd`, `severity_p95_jnd` | `0.00+` JND | `0.00 / 0.00` | **Lower is better** (Blind mode) |
| `Intro(M/P95)` | `introduced_mean_jnd`, `introduced_p95_jnd` | `0.00+` JND | `0.00 / 0.00` | **Lower is better** (`--ref` mode) |
| `RawM` | `severity_mean_jnd` | `0.00+` JND | `0.00` | Mean total visible severity (`--ref` mode) |
| `Peak` | `peak_severity_jnd` | `0.00+` JND | `0.00` | **Lower is better** (worst frame severity) |
| `Luma/Chroma` | `luma_mean_jnd`, `chroma_mean_jnd` | `0.00+` JND | `0.00 / 0.00` | **Lower is better** (achromatic vs chromatic) |
| `Area%` | `banded_area_pct` | `0.0% – 100.0%` | `0.0%` | Mean percentage of `16x16` tiles `>= 1.0 JND` |
| `Ranges` | `banded_ranges.length` | `0..N` | `0` | Count of contiguous detected banded ranges |

---

## Detection Pipeline

All spatial stages run in `DEVICE_LOCAL` Vulkan 1.3 SPIR-V compute shaders (`banding_jnd.comp`, `banding_eval.comp`) with matching AVX2 CPU fallback (`libs/fidelis-metrics/src/banding.cpp` and `libs/fidelis-metrics/src/banding_reduce.cpp`):

1. **ITU-R BT.1886 Annex 1 Physical Luminance & Barten CSF Opponent Transform (`J_L`, `J_RG`, `J_BY`)**:
   - Converts planar `8/10/12/16-bit` or `Float32` `YUV420/422/444/RGB/Gray` frames into display luminance `L` in `cd/m²` (`--nits`, default `100.0 cd/m²` SDR peak white, `0.05 cd/m²` black floor; HDR PQ/HLG hooks supported). For SDR inputs, applies the ITU-R BT.1886 Annex 1 black-level offset `L = L_W * ((V + b) / (1 + b))^2.4` (`b ≈ 0.044` at `0.05 – 100 cd/m²`) so deep-shadow quantization steps (`Y = 16 – 35`) retain their physical contrast on calibrated displays.
   - Maps luminance through the analytical integral of the Weber–DeVries–Rose Barten threshold `T_L(L) = 0.0155 * (sqrt(L) + 0.55)^2`:
     ```text
     J_L = (2 / 0.0155) * (ln(sqrt(L) + 0.55) + 0.55 / (sqrt(L) + 0.55)) - 183.14
     ```
   - Computes mesopic luminance-normalized chromatic opponent channels `J_RG = 24 * (R_n - G_n) / (L + 6.5)` and `J_BY = 16 * (0.5 * (R_n + G_n) - B_n) / (L + 6.5)`.
2. **Raw Unblurred `4x4` Cell Bald-Plateau & Roughness Analysis (Pass 0)**:
   - Operates directly on the unblurred perceptual planes so film grain and dither are never blurred into artificial steps.
   - Classifies each pixel as locally flat ("bald") when its 4-neighbor maximum difference is `< 0.36 JND` (chroma channels additionally require local luma 4-neighbor difference `< 1.20 JND` to exclude `4:2:0` subsampling bleed on luma edges).
   - Marks a `4x4` cell as a bald plateau (`>= 11/16` bald pixels), recording its bald fraction, mean plateau level, internal pixel slope, maximum edge jump, and non-edge roughness (`grain_mask_jnd`). Properly dithered gradients and grainy film footage fail the raw baldness gate directly at the pixel level.
3. **4-Direction 3-Ribbon (`20x4 px`) Edge-Blocked Bald-Terrace Staircase March (Pass 1)**:
   - Evaluates oriented `5`-cell (`20x4 px`) tangent-coherent bald ribbons along `0°, 45°, 90°, 135°` (requiring `>= 4/5` contiguous bald cells within `0.42 JND` of the center cell).
   - Marches outward along `+u` and `-u` up to `48` cells (`192 px`) to capture both narrow (`8–16 px`) and broad (`60–192 px`) sky/water contour sheets, aborting immediately at sharp object silhouettes (`> 20 JND` luma, `> 10 JND` chroma, or `> 5 JND` luma edge during chroma marching).
   - Requires three monotonically ordered bald ribbons (`Ribbon_- < Ribbon_0 < Ribbon_+`), subtracts continuous-ramp drift (`excess = |dj| - 1.35 * dist * mean_slope`) so smooth unquantized Float32/16-bit gradients yield exact `0.000`, and pools `4x4` cells per `16x16` macro-tile via `L^3` mean.
4. **Connected Macro-Tile Support & Temporal Flicker / Shot-Cut Gating**:
   - Applies `3x3` macro-tile Rank-3 connected support (Rank-2 on frame borders) so isolated single-tile hits are discarded while continuous contour bands are preserved.
   - Detects hard scene cuts via an impulsive whole-frame luminance shift gate (`mean |Delta J_L| > 15.0 JND`, `> 55%` of tiles shifted `> 7.5 JND`, and `> 2.2 * prev_frame_dj + 5.0`), avoiding false splits during continuous camera motion.
   - Applies motion-masking attenuation (`Delta J_L` across `4.5 – 12.0 JND`), boosts persistent stationary contours (`1.14x`), and tracks static-background contour oscillation (`temporal_flicker_jnd`) from GOP/B-frame quantizer pumping.
5. **Localized Spatial & Clip-Level Temporal Pooling**:
   - Per frame: `severity_jnd = 0.55 * MeanTop6%(tiles) + 0.35 * P98(tiles) + 0.10 * MeanTop15%(tiles)` (with diagnostic `luma_jnd`, `shadow_jnd`, `mid_high_jnd`, `chroma_jnd`, and `temporal_flicker_jnd` pooled over `MeanTop6%`) so localized sky or shadow-corner banding (`5% – 15%` of frame area) registers cleanly without dilution by textured foregrounds.
   - Across clip: ~1-second windows (`0.75 * Mean + 0.25 * P10`) pooled with `0.55 * HarmonicMean + 0.30 * P5 + 0.15 * P1`.

---

## Score Calibration & Verdict Tiers

### Piecewise Calibration (`severity_jnd -> Score`)

| Severity (`JND`) | `0.00` | `0.35` | `0.85` | `1.60` | `3.00` | `5.50` | `9.00` | `>= 14.0` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `Score` (`0–100`) | `100.0` | `97.5` | `93.0` | `86.0` | `74.0` | `52.0` | `25.0` | `0.0` |

### Verdict Tiers

| `Score` Range | Verdict Tier | Meaning |
| :--- | :--- | :--- |
| `96.00 – 100.00` | **Clean / Imperceptible** | No perceptible false contours; smooth gradients or well-masked dither/grain. |
| `91.00 – 95.99` | **Negligible / Trace** | Sub-threshold or isolated trace stepping only visible under extreme inspection. |
| `82.00 – 90.99` | **Subtle Banding** | Mild contour steps in smooth dark shadows or skies; light debanding or higher bitrate recommended. |
| `68.00 – 81.99` | **Moderate Banding** | Clearly visible quantization terraces in gradient scenes. |
| `45.00 – 67.99` | **Noticeable Banding** | Distracting staircase contours or GOP contour flicker across shots. |
| `0.00 – 44.99` | **Severe Banding** | Heavy posterization or widespread false contouring. |

---

## Contiguous Frame-Range Segmentation & Export Formats

### Hysteresis Range Detector

Frame ranges are segmented on the active per-frame severity (`introduced_jnd` when `--ref` is set, `severity_jnd` in blind mode):

- **Entry threshold**: `>= threshold` (`--threshold`, default `1.00 JND`).
- **Sustain threshold**: `>= 0.72 * threshold` while inside an active range.
- **Intra-shot gap bridging & minimum duration**: Bridges up to `3` sub-sustain frames within the same shot, splits immediately at any frame with `is_scene_cut == true` so exported ranges respect shot boundaries, and filters transient `< 4`-frame spikes on multi-shot clips (`>= 16` frames) unless `peak >= 2.2 * threshold`.
- **Per-range diagnosis**: Classifies dominant cause (`Temporal contour flicker / GOP pumping`, `4:2:0 chroma gradient banding`, `Dark shadow luma banding`, `Midtone / sky luma gradient banding`, or `Subtle localized false contouring`), prefixed with `[Introduced]` or `[Source]` in `--ref` mode.

### `--ranges <file|dir>` Export (AviSynth `ReplaceFramesSimple` Compatible)

Each detected range is written as `<start_frame> <end_frame>` followed by an inline `#` metadata comment table:

```text
# Fidelis v0.1.0 Banding Frame Ranges | Input: source.avs | Mode: Blind | Threshold: 1.00 JND | Ranges: 2
# Format: <start_frame> <end_frame>   # compatible with AviSynth ReplaceFramesSimple
# Columns: Start  End  # Len | Start-End Time | MeanSev | PeakSev | Score | Area% | Diagnosis
120 239   #  120f | 00:00:05.005-00:00:09.968 | sev 3.40 (peak 4.92) | score 70.48 | area 18.2% | Dark shadow luma banding
840 935   #   96f | 00:00:35.035-00:00:38.997 | sev 2.55 (peak 3.75) | score 77.86 | area 14.0% | 4:2:0 chroma gradient banding
```

Because AviSynth `ReplaceFramesSimple(clip, debanded, filename="ranges.txt")` parses `start end` pairs and ignores `#` comments, the exported file works both as a readable `[range][severity]` table and as a direct scene-deband mapping list. When `<dir>` is a directory (or multiple inputs are given with a directory path), one `<stem>_fidelis_ranges.txt` file is written per input.

### `--conditionalreader [file|dir]` Export (AviSynth+ `ConditionalReader`)

Exports a plain-text boolean file for the built-in AviSynth+ `ConditionalReader` and `ConditionalFilter` core filters (requiring no external plugins). Leading `#` comments document the input, mode, threshold, usage snippet, and per-range metrics, followed by `Type Bool`, `Default False`, and inclusive frame entries (`R <start> <end> True` for multi-frame ranges, `<frame> True` for single-frame hits):

```text
# Fidelis v0.1.0 AviSynth+ ConditionalReader Banding Ranges
# Input: source.avs | Mode: Blind | Threshold: 1.00 JND | Ranges: 2
# AviSynth+ usage:
#   ConditionalFilter(src, debanded, src, "IsBanded")
#   ConditionalReader("source_fidelis_conditionalreader.txt", "IsBanded", false)
# Detected ranges (Start-End | Len | Start-End Time | MeanSev | PeakSev | Score | Area% | Diagnosis):
#   120-239 |  120f | 00:00:05.005-00:00:09.968 | sev 3.40 (peak 4.92) | score 70.48 | area 18.2% | Dark shadow luma banding
#   840-935 |   96f | 00:00:35.035-00:00:38.997 | sev 2.55 (peak 3.75) | score 77.86 | area 14.0% | 4:2:0 chroma gradient banding
Type Bool
Default False

R 120 239 True
R 840 935 True
```

Example AviSynth+ script applying selective debanding only to flagged ranges:

```avisynth
src = ...
debanded = src.neo_f3kdb(...)  # your deband filter chain
ConditionalFilter(src, debanded, src, "IsBanded")
ConditionalReader("source_fidelis_conditionalreader.txt", "IsBanded", false)
```

Notes:
- Place `ConditionalReader` **after** `ConditionalFilter` in the script because AviSynth pulls frames bottom-up (`ConditionalReader` sets `IsBanded` before requesting the frame from `ConditionalFilter`). Classic 6-argument `ConditionalFilter(src, debanded, src, "IsBanded", "==", "true")` is also supported.
- If using AviSynth+ multithreading (`Prefetch(N)`), apply `Prefetch` upstream of `ConditionalFilter`/`ConditionalReader` so worker threads do not race on the runtime variable.
- Omitting `[file|dir]` writes `<stem>_fidelis_conditionalreader.txt` next to each input. Passing a directory writes `<dir>/<stem>_fidelis_conditionalreader.txt` per input. Because AviSynth `ConditionalReader` allows only one `Type` header per file, passing a single filename with multiple inputs writes `<target_stem>_<input_stem><ext>` per input. Alias: `--conditional-reader`.

### `--trace <file.csv>` Export

Writes per-frame timeline data with columns:

`input,frame,timestamp_sec,banding_score,severity_jnd,introduced_jnd,source_jnd,luma_jnd,shadow_jnd,chroma_jnd,flicker_jnd,banded_area_pct,grain_mask_jnd,scene_cut`

### `--json <file>` Schema

Exports top-level session metadata (`fidelis_version`, `mode`, optional `reference`, `compute_backend`, `range_threshold_jnd`, `total_frames_evaluated`) and `reports[]` containing summary metrics, `banded_ranges[]`, `worst_windows[]`, and (when `--trace` is also provided) `frame_trace[]`.
