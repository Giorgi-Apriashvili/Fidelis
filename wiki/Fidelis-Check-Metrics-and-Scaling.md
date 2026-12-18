# Fidelis Check — Metrics, Terms & Scaling

Reference for every header field, table column, JSON field, calibration curve, and diagnostic label produced by `fidelis check`.

## Example Output

```text
=====================================================================================
Fidelis v1.1.1 | Source: Source.avs (1920x804, 23.976 fps, 8-bit, AviSynth+ (.avs))
Compute: Vulkan (NVIDIA GeForce RTX 4090) + AVX2 (32T) | Content Profile: Fine Grain | Evaluated: 4200 frames
Date: 2026-12-16 01:05:10
=====================================================================================

Rank Encode                      Score  Verdict Tier                   CVVDP SSIMU2(M/P5)  Grain  Shad%   Peak  Band
-----------------------------------------------------------------------------------------------------------------
#1   z0.mkv                      91.85  Visually Transparent           9.842  92.6/89.3    94.8  97.2%   0.25  0.04

Worst Scene Windows (Diagnostic Breakdown):
  z0.mkv
    [00:01:01.061 | frames  1464-1487 ] score  89.40 - Mild dark-shadow grain softening
```

---

## Report Header Fields

| Field | Meaning |
| :--- | :--- |
| `Source` | Source filename, active dimensions (`WxH`), frame rate, bit depth, and active decoder backend (`AviSynth+ (.avs)`, `AviSynth+ (FFVideoSource/...)`, `FFmpeg Stream`, or `Native Y4M`). |
| `Compute` | Execution backend: `Vulkan (<GPU>) + AVX2 (<N>T)` when the Vulkan 1.3 compute pipeline executes planar color conversion (`YUV/RGB -> LinearRGB + DKL + XYB`) and all five psychovisual analyzers (`CVVDP`, `SSIMULACRA2`, `GrainTexture`, `Butteraugli`, `Banding`) in `DEVICE_LOCAL` VRAM on a dedicated async-compute queue with `HOST_CACHED` staging buffers while `<N>` CPU threads handle parallel decoding, staging, and final tile reductions; or `CPU AVX2 (<N>T)` when running pure CPU. |
| `Content Profile` | Dominant film-grain regime voted across evaluated frames (see [Content Profiles & Pillar Weights](#content-profiles--pillar-weights)). |
| `Evaluated` | Total sampled frames evaluated after `--start`, `--frames`, and `--every`. |
| `Date` | Local wall-clock timestamp (`YYYY-MM-DD HH:MM:SS`) recorded in console and `--log` reports. |

---

## Summary Table Columns at a Glance

| Column | JSON Key(s) | Native Range | Lossless Value | Direction |
| :--- | :--- | :--- | :--- | :--- |
| `Rank` | `rank` | `1..N` | `#1` | Sorted by `Score` descending |
| `Encode` | `encode` | Filename | — | Truncated at 24 chars in table |
| `Score` | `transparency_score` | `0.00 – 100.00` | `100.00` | Higher is better |
| `Verdict Tier` | `tier` | 7 tiers | `Reference / Master` | Derived from `Score` |
| `CVVDP` | `cvvdp_jod_mean` | `0.000 – 10.000` JOD | `10.000` | Higher is better |
| `SSIMU2(M/P5)` | `ssimulacra2_mean`, `ssimulacra2_p5` | `-inf .. 100.0` | `100.0 / 100.0` | Higher is better |
| `Grain` | `grain_fidelity` | `0.0 – 100.0` | `100.0` | Higher is better |
| `Shad%` | `shadow_grain_retention` | `0.0% – 100.0%+` | `100.0%` (`1.0000`) | Target `100.0%` (`< 100%` loss, `> 102%` boost) |
| `Peak` | `butteraugli_peak_p99` | `0.00+` distance | `0.00` | **Lower is better** |
| `Band` | `banding_introduced_jnd` | `0.00+` JND | `0.00` | **Lower is better** (encoder-introduced banding) |

---

## Detailed Term & Scaling Definitions

### `Score` (`transparency_score`, `0.00 – 100.00`)

Composite transparency grade combining four psychovisual pillars (`CVVDP`, `SSIMU2`, `Grain`, and `Peak`).

1. **Per-frame calibrated fusion**: Each metric is mapped onto a `0–100` sub-grade (`G_cv`, `G_s2`, `G_gr`, `G_pk`) and combined using the frame's Content Profile weights, subtracting any oversharpening or encoder-introduced banding penalty (`band_pen = min(22, 2.6 * (introduced_jnd - 0.45)^1.15)` when `introduced_jnd > 0.45 JND`, `0` otherwise):
   ```text
   frame_score = clamp(w_cv * G_cv + w_s2 * G_s2 + w_gr * G_gr + w_pk * G_pk - 0.45 * oversharpen_penalty - band_pen, 0, 100)
   ```
   Frames with zero measurable distortion (`SSIMU2 >= 99.9999`, `CVVDP >= 9.9999`, `Peak < 1e-6`) receive an exact `100.00`.
2. **Scene-window pooling (~1 second per window)**: Evaluated frames are grouped into consecutive windows of `round(fps / stride)` frames (e.g., 24 frames at 23.976 fps with `--every 1`). Each window blends the window mean with its 10th-percentile worst frames so intra-GOP B-frame dips register directly:
   ```text
   window_score = 0.75 * Mean(window_frames) + 0.25 * P10(window_frames)
   ```
3. **Tail-weighted encode score**: Window scores are pooled across the clip so isolated damaged scenes pull the final score down:
   ```text
   Score = 0.55 * HarmonicMean(windows) + 0.30 * P5(windows) + 0.15 * P1(windows)
   ```

### `Verdict Tier` (`tier`)

Upper-bound scores (`82.00 – 100.00`) are subdivided into four distinct tiers corresponding to progressively stricter visual inspection thresholds:

| `Score` Range | Verdict Tier | Interpretation |
| :--- | :--- | :--- |
| `97.00 – 100.00` | **Reference / Master** | Bit-exact or master-level parity; negligible measurable loss even under zoomed frame-by-frame inspection. |
| `93.00 – 96.99` | **Archival Transparent** | 1:1 rapid A/B flicker-toggle transparent; fine film grain, dark shadows, and B-frames remain intact. |
| `88.00 – 92.99` | **Visually Transparent** | Indistinguishable in normal playback and standard 1:1 pause inspection; tiny grain variance only under zoomed A/B toggle. |
| `82.00 – 87.99` | **Playback Transparent** | Transparent at normal playback speed; subtle grain or dark-shadow softening visible in 1:1 pause toggle. |
| `70.00 – 81.99` | **Near-Transparent** | Noticeable pause-inspection softening, mild localized bald patches, or subtle edge loss. |
| `50.00 – 69.99` | **Perceptible Loss** | Compression artifacts, shadow grain loss, or sticky temporal grain visible during playback. |
| `0.00 – 49.99` | **Degraded / Non-Transparent** | Obvious blocking, smearing, flicker pumping, or structural damage. |

### `CVVDP` (`cvvdp_jod_mean` / `cvvdp_jod_p5`, `0.000 – 10.000` JOD)

ColorVideoVDP spatio-temporal metric built on `castleCSF` in Just-Objectionable-Difference (JOD) units:

- Converts frames into physical display luminance (`--nits`, default `100.0 cd/m²` peak white, `0.05 cd/m²` black floor, `60 PPD`) and D65 opponent channels: sustained achromatic (`Ach`), 4-frame transient temporal achromatic (`Ach` flicker), red-green (`RG`), and yellow-blue (`YB`), with phase-uncertain contrast masking.
- **Scale**: `10.000` is lossless. Real high-bitrate encodes typically cluster in `9.70 – 9.96 JOD`, so the calibration curve concentrates high slope resolution across the upper JOD range.
- **Piecewise-linear calibration (`CVVDP JOD -> G_cv`)**:

| CVVDP JOD | `<= 7.50` | `9.10` | `9.50` | `9.70` | `9.80` | `9.88` | `9.94` | `10.00` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| Sub-grade `G_cv` | `0` | `38` | `64` | `80` | `88.5` | `94` | `97.5` | `100` |

### `SSIMU2(M/P5)` (`ssimulacra2_mean` / `ssimulacra2_p5`, `-inf .. 100.0`)

6-scale linear-RGB downsampled SSIMULACRA2 computed in perceptual opsin `XYB` space:

- Displays **`Mean / P5`** in the table: average frame score across the clip alongside the 5th-percentile worst frames (JSON also exports `ssimulacra2_p1`).
- Computes structural similarity plus asymmetric artifact maps separating ringing/blockiness (spurious high-frequency edges) from detail-smoothing loss using `L1` and `L4` norms.
- **Scale**: `100.0` is lossless; values can drop below `0` on heavily damaged frames. The upper segment (`85 – 100`) keeps high resolution so high-bitrate encodes remain well separated.
- **Piecewise-linear calibration (`SSIMU2 -> G_s2`)**:

| SSIMU2 Score | `<= 0.0` | `55.0` | `76.0` | `85.0` | `89.0` | `93.0` | `96.5` | `100.0` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| Sub-grade `G_s2` | `0` | `40` | `68` | `82` | `88` | `93` | `97` | `100` |

### `Grain` (`grain_fidelity`, `0.0 – 100.0`)

Film-grain and high-frequency texture fidelity score (`100.0` = exact grain preservation):

- Converts linear luma to cube-root perceptual luma (`cbrt(Y + 1e-4)`), decomposes into 3 Difference-of-Gaussians bands (`fine`: `perc - G(1.0)`, `medium`: `G(1.0) - G(2.2)`, `coarse`: `G(2.2) - G(4.5)`), and evaluates `32x32` tiles while masking out hard object edges via a Sobel gradient mask.
- Starts at `100.0` and subtracts penalties for:
  - Fine, medium, and coarse band energy loss (`retention < 1.0`) or artificial boosting (`retention > 1.02`),
  - Dark-shadow grain loss (`Shad%`),
  - Localized bald-patch uniformity (`bald_patch_p5 < 0.98` mild upper-bound slope, steeper below `0.90`),
  - Temporal grain refresh (`temporal_grain_refresh < 0.96` mild upper-bound slope, steeper below `0.85`),
  - High-frequency oversharpening (`fine_retention > 1.07`, adding up to `35.0` penalty points).

### `Shad%` (`shadow_grain_retention`, `0.0% – 100.0%+`)

Dark-shadow film grain retention percentage (exported in JSON as a `0.0 – 1.0+` ratio):

- Measures combined fine + medium grain RMS retention (`0.55 * fine_rms + 0.45 * med_rms`) strictly across `32x32` non-edge tiles whose source mean linear luminance is `< 0.08` (`< 8%` linear light).
- **Scale**: `100.0%` (`1.0000`) means shadow grain energy matches the source. Below `100%` indicates shadow grain stripping (common under aggressive AQ/psy-rd starvation); `< 93.0%` triggers `Mild dark-shadow grain softening` and `< 78.0%` triggers `Shadow grain stripping`. Values `> 102%` indicate added shadow noise or ringing.

### `Peak` (`butteraugli_peak_p99`, `0.00+` — lower is better)

Localized `16x16` worst-tile Butteraugli perceptual distance guardrail:

- Computes mutual-masked opsin `XYB` error per frame and takes the worst `16x16` tile distance per frame; the summary column reports the **99th percentile (`P99`)** across all evaluated frames so isolated localized defects (smeared subtitles/credits, localized macroblocking) are exposed even when full-frame averages look high.
- **Scale**: **`0.00` is lossless and lower is better**. Values `< 0.28` correspond to archival/master local tiles; values `0.28 – 0.50` indicate subtle local softening; values `> 0.90` indicate noticeable localized defects.
- **Piecewise-linear calibration (`Peak -> G_pk`)**:

| Peak Distance | `0.00` | `0.12` | `0.28` | `0.50` | `0.90` | `1.80` | `>= 4.00` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| Sub-grade `G_pk` | `100` | `97.5` | `93` | `85` | `68` | `40` | `0` |

---

## Content Profiles & Pillar Weights

Fidelis measures the source frame's non-edge high-frequency RMS (`source_grain_sigma`) to classify each frame's `GrainRegime` and adjust pillar weights automatically:

| Content Profile | Source Grain `sigma` | `CVVDP` (`w_cv`) | `SSIMU2` (`w_s2`) | `Grain` (`w_gr`) | `Peak` (`w_pk`) |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **Clean Digital** | `< 0.0045` | `40%` | `35%` | `10%` | `15%` |
| **Fine Grain** | `0.0045 – 0.0115` | `36%` | `30%` | `22%` | `12%` |
| **Medium Film Grain** | `0.0115 – 0.0220` | `33%` | `25%` | `32%` | `10%` |
| **Heavy 35mm Film Grain** | `>= 0.0220` | `33%` | `25%` | `32%` | `10%` |

---

## Additional JSON-Only Metrics (`--json`)

| JSON Field | Range | Meaning |
| :--- | :--- | :--- |
| `cvvdp_jod_p5` | `0.000 – 10.000` | 5th-percentile worst-frame CVVDP JOD score. |
| `ssimulacra2_p1` | `-inf .. 100.0` | 1st-percentile worst-frame SSIMULACRA2 score. |
| `bald_patch_p5` | `0.0000 – 1.0000+` | Mean across frames of the 5th-percentile `32x32` tile grain retention; catches localized SAO/deblocking smearing. |
| `temporal_grain_refresh` | `0.0000 – 1.0000+` | Ratio of frame-to-frame non-edge HF `L1` variation (`encode / source`); `1.0` = organic grain motion, `< 0.65` = sticky/frozen "wallpaper" grain. |
| `oversharpen_penalty` | `0.0 – 35.0` | Penalty applied when `fine_retention > 1.07` (`min(35, (fine_retention - 1.07) * 55)`), guarding against sharpening cheats. |
| `butteraugli_3norm` | `0.0000+` | Frame-mean Butteraugli 3-norm spatial error distance (lower is better). |
| `banding_score` | `0.00 – 100.00` | Encoder-introduced banding cleanliness score (`100.00` = zero added banding). |
| `banding_introduced_jnd` | `0.0000+` | Pooled (`0.50 * Mean + 0.50 * P95`) encoder-introduced banding severity in JND units (`Band` column). |
| `banding_raw_jnd` | `0.0000+` | Frame-mean total visible banding in the encode (including inherited source banding). |
| `introduced_banded_ranges` | array | Contiguous frame ranges where the encode introduced `>= 1.00 JND` false contouring above the source. |

---

## Worst Scene Windows (Diagnostic Breakdown)

The console and `--log` report show the **3 lowest-scoring ~1-second scene windows** per encode (`--json` stores up to **5**), formatted as `[HH:MM:SS.mmm | frames start-end] score XX.XX - <Diagnosis>`.

Each window is assigned the first matching primary diagnosis in priority order (severe thresholds 1–7 are checked first, followed by fine-grained upper-bound diagnostics 8–15 for `80–100` encodes):

| Priority | Diagnosis Label | Trigger Threshold (Window Mean / Score) |
| :---: | :--- | :--- |
| 1 | `Artificial oversharpening / HF boost` | `oversharpen_penalty > 4.0` |
| 2 | `Encoder-introduced chroma / shadow / gradient banding` | `banding_introduced_jnd > 1.8` |
| 3 | `Sticky / frozen temporal grain` | `temporal_grain_refresh < 0.65` |
| 4 | `Shadow grain stripping` | `shadow_grain_retention < 0.78` (`Shad% < 78.0%`) |
| 5 | `Localized bald patch / smearing` | `bald_patch_p5 < 0.78` |
| 6 | `Temporal flicker / quantizer pumping` | `transient_flicker_dist > 0.35` |
| 7 | `Localized peak defect` | `butteraugli_peak > 2.2` |
| 8 | `Ringing / blockiness artifact` | `ringing_artifact > 0.12` |
| 9 | `Negligible master-level variance` | `window_score >= 97.0` |
| 10 | `Mild encoder-introduced banding` | `banding_introduced_jnd > 0.85` |
| 11 | `Mild HF sharpening / grain boost` | `oversharpen_penalty > 1.2` |
| 12 | `Mild temporal grain damping` | `temporal_grain_refresh < 0.86` |
| 13 | `Mild dark-shadow grain softening` | `shadow_grain_retention < 0.93` (`Shad% < 93.0%`) |
| 14 | `Mild localized grain softening` | `bald_patch_p5 < 0.88` |
| 15 | `Mild temporal B-frame fluctuation` | `transient_flicker_dist > 0.16` |
| 16 | `Mild localized detail / edge loss` | `butteraugli_peak > 0.55` |
| 17 | `Mild ringing / mosquito noise` | `ringing_artifact > 0.05` |
| 18 | `General structural compression loss` | Default when none of the above thresholds trips |
