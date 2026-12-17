# Fidelis Dirty Lines — Detection, Metrics & Repair

Technical reference for `fidelis lines` (aliases: `fidelis borders`, `fidelis dirty-lines`), its spatio-temporal active-border analysis model, score calibration, AviSynth+ repair presets, and export formats.

## Example Output

```text
=====================================================================================
Fidelis v1.1.0 | Mode: Dirty-Lines Analysis (2 inputs, Auto-Crop: On)
Compute: Vulkan (NVIDIA GeForce RTX 4090) + AVX2 (32T) | Threshold: 1.00 JND | Evaluated: 3600 frames
Date: 2026-12-17 19:00:00
=====================================================================================

Rank Input                     Score  Verdict Tier             Edges(LTRB) Sev(M/P95)   Peak ActiveCrop  Ranges
---------------------------------------------------------------------------------------------------------------
#1   fixed.avs                 99.10  Clean Borders            L0 T0 R0 B0  0.08/0.24   0.42 1920x804         0
#2   source.mkv                78.40  Moderate Dirty Lines     L0 T1 R0 B1  1.85/4.20   5.10 1920x804         2

Per-Edge Breakdown (source.mkv):
  Detected Active Box: 1920x804 -> Crop(0, 138, -0, -138)
  Edge    Depth  MaxPx    Aff% MeanJND  LumaJND   ChJND  Dominant Class
  Left      0px    0px    0.0%    0.04    +0.01    0.02  Clean border
  Top       1px    2px   38.5%    1.62    -1.58    0.11  Dimmed / soft-matte edge
  Right     0px    0px    0.0%    0.05    -0.02    0.01  Clean border
  Bottom    1px    1px   42.0%    1.48    -1.44    0.09  Dimmed / soft-matte edge

Recommended AviSynth+ Repair (source.mkv):
  # Fidelis v1.1.0 Dirty-Lines Repair (Preset: ContinuityFixer)
  Crop(0, 138, -0, -138)  # detected active box 1920x804 (omit if already cropped)
  fix_1 = ContinuityFixer(left=0, top=1, right=0, bottom=1, radius=2)  # L0 T1 R0 B1
  fix_2 = FillMargins(0, 0, 0, 1)  # L0 T0 R0 B1
  ConditionalSelect("dl", last, fix_1, fix_2)
  ConditionalReader("source_fidelis_lines_conditionalreader.txt", "dl")
```

---

## Summary & Per-Edge Columns

| Column | JSON Key(s) | Native Range | Clean Value | Direction |
| :--- | :--- | :--- | :--- | :--- |
| `Score` | `cleanliness_score` | `0.00 – 100.00` | `100.00` | Higher is better |
| `Verdict Tier` | `tier` | 6 tiers | `Clean Borders` | Derived from `Score` |
| `Edges(LTRB)` | `edges[].dominant_depth_px` | `0..4 px` per edge | `L0 T0 R0 B0` | Dominant affected depth (`Left`, `Top`, `Right`, `Bottom`) |
| `Sev(M/P95)` | `severity_mean_jnd`, `severity_p95_jnd` | `0.00+` JND | `0.00 / 0.00` | **Lower is better** |
| `Peak` | `peak_severity_jnd` | `0.00+` JND | `0.00` | **Lower is better** (worst frame border severity) |
| `ActiveCrop` | `recommended_crop` | `WxH` (`Crop(...)`) | Full or matte crop | Consensus `mod2` active picture box |
| `Ranges` | `dirty_ranges.length` | `0..N` | `0` | Contiguous dirty-line frame ranges |
| `Depth / MaxPx` | `dominant_depth_px`, `max_depth_px` | `0..4 px` | `0px` | Dominant vs maximum depth per edge |
| `Aff%` | `affected_pct` | `0.0% – 100.0%` | `0.0%` | Percentage of frames exceeding threshold on that edge |
| `LumaJND / ChJND` | `mean_jnd` (signed luma / chroma) | signed / `0.00+` JND | `0.00` | Negative = dimmed, positive = bright overshoot; chroma magnitude |

---

## Detection Pipeline

Spatial border bounds and segment statistics run identically on Vulkan 1.3 SPIR-V compute (`dirty_lines.comp` via `VulkanDirtyLinesPipeline`, reusing `color_to_rgb_dkl.comp` and `banding_jnd.comp`) and AVX2 CPU (`libs/fidelis-metrics/src/dirty_lines.cpp`), feeding the shared bidirectional shot reducer (`libs/fidelis-metrics/src/dirty_lines_reduce.cpp`):

1. **Per-Shot Active Picture & Letterbox/Pillarbox Detection**:
   - Evaluates 64 evenly distributed samples across the central `[8%..92%]` span of outer rows/columns in ITU-R BT.1886 Barten-CSF JND above the black floor (`J_L - J_black`). A line is classified as flat matte black iff `<= 4/64` samples exceed `2.4 JND` and clamped (`<= 8.0 JND`) standard deviation is `<= 0.75 JND`.
   - Enforces a minimum matte bar thickness of `6 px` so `1–4 px` dead/dark border scanlines on already-cropped `.avs` scripts are not swallowed as letterbox bars.
   - Snaps matte margins to `mod2` floor (`(margin / 2) * 2`) matching YV12/4:2:0 AviSynth `Crop(L, T, -R, -B)`, so odd-pixel soft-matte leftovers remain at `d = 0` and are detected cleanly.
   - Validates non-zero per-shot letterbox (`T/B`) or pillarbox (`L/R`) margins before accepting them: an axis is accepted only when frame margins are stable (`P90 - P10 <= 2 px`), symmetric (`|L - R| <= 8 px` or `|T - B| <= 8 px`), and bordered by active picture content (`mean active fraction >= 0.40`, `mean ref >= 28 JND` above black floor). Dark fade or dark-vignetted shots fall back to the clip-wide bright-shot consensus crop (and ignore per-frame measurements taken inside a shifted dark edge), while bright variable-aspect cuts (such as IMAX `1.78:1 <-> 2.39:1`) update boundaries per shot and set `has_variable_aspect`.
2. **Segment-Wise Interior Continuity Prediction (`d = 0..3 px`)**:
   - Divides each active border (`Left`, `Top`, `Right`, `Bottom`) into `32 px` tangent segments (`>= 5.66x` random grain attenuation per segment).
   - Evaluates inward-to-outward (`d = 3 -> 0`) against an adaptive clean interior anchor `a` (initialized at `v = 4`, advancing outward to `d` when `|dl| < 0.72 + ctrl_luma`, `dc < 0.72 + ctrl_chroma`, and `dead_frac < 0.20`) so `2–4 px` flat dimmed or multi-row ringing borders are never masked by extrapolating from another dirty row.
   - Combines an un-clamped (`±24 JND/px`) local parabolic continuation over `(a, a+1, a+2, a+3)` with a symmetric ordinary-least-squares (OLS) linear ramp fit across `v = 4..12` (when interior RMSE `< 1.35 + 0.22 * |slope|`), a zero-order anchor continuity bound (`|residual| <= |arr[d] - arr[a]|`), and a direct neighbor step-kink gate when `a == d + 1`. This tracks steep curved out-of-focus bokeh, interior ridge crests near `v = 4`, and 8-bit gradient staircases cleanly without masking multi-row flat dirty borders.
   - Applies high-frequency Edge-CSF attenuation across `d = 0..3` (`{0.36, 0.42, 0.48, 0.52}` for luma and `{0.45, 0.50, 0.55, 0.58}` for chroma, with matching interior control baseline scaling) to match reduced human contrast sensitivity to narrow `1–4 px` border stripes compared with broad low-frequency banding.
3. **Recoverable vs. Dead Scanline Classification**:
   - Measures pixel-level AC standard deviation ratio (`ac_ratio`), adjacent AC correlation (`ac_corr`), and studio-black blanked pixel fraction (`dead_frac`):
     - **Dimmed / soft-matte edge**: negative luma residual with intact texture -> `ContinuityFixer` / `BalanceBorders`.
     - **Bright overshoot / ringing halo**: positive luma overshoot (with optional inward dark trough) -> `ContinuityFixer`.
     - **4:2:0 chroma bleed / edge fringe**: dominant opponent chroma (`J_RG` / `J_BY`) discontinuity -> `ContinuityFixer` / `BalanceBorders`.
     - **Dead / blanked scanline**: flat black full-row or half-blanked broadcast/telecine scanline (`ac_ratio < 0.22`) -> `FillMargins` or extra `mod2` `Crop`.
4. **Three-Layer False-Positive Defenses**:
   - **Across-border signed net mean & span coherence**: Zero-mean 35mm film grain cancels across segments; recoverable luma/chroma lines require `>= 48%` of active lit segments and `>= 24%` of the full active border length (`max(active_segs, 0.50 * total_segs)`), plus `>= 68%` sign coherence, preventing localized foreground objects on dark borders from triggering full-border defects.
   - **Interior control rows (`v = 6, 8, 10, 12`)**: Normalizes each segment against its own interior second-difference baseline (`1.35 * median_4`), suppressing Venetian blinds, stripes, and periodic textures.
   - **Bidirectional within-shot temporal pinning**: Detects shot cuts from a `4x4` luma grid and checks full-shot consistency (`[shot_start .. shot_end]`), attenuating transient camera-pan/tilt crossings, filtering isolated 1-frame non-dead mid-shot spikes, and preserving stationary border defects from the first frame to the last frame of each shot.

---

## Score Calibration & Verdict Tiers

Per-frame severity combines the worst edge and secondary edges: `frame_sev = max_e + 0.30 * sum(other_e)`, pooled into ~1-second windows (`0.75 * Mean + 0.25 * P10`) and across the clip via `0.55 * HarmonicMean + 0.30 * P5 + 0.15 * P1`.

| Severity (`JND`) | `0.00` | `0.35` | `0.90` | `1.70` | `3.20` | `5.80` | `9.50` | `>= 14.5` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `Score` (`0–100`) | `100.0` | `97.5` | `92.5` | `84.0` | `70.0` | `48.0` | `22.0` | `0.0` |

| `Score` Range | Verdict Tier |
| :--- | :--- |
| `96.00 – 100.00` | **Clean Borders** |
| `91.00 – 95.99` | **Negligible Edge Trace** |
| `82.00 – 90.99` | **Mild Dirty Lines** |
| `68.00 – 81.99` | **Moderate Dirty Lines** |
| `45.00 – 67.99` | **Noticeable Dirty Borders** |
| `0.00 – 44.99` | **Severe Dirty Borders** |

---

## AviSynth+ Repair Presets & Exports

- **Global vs. Scene-Selective Detection**: If `>= 85%` of active non-fade frames share one constant non-zero `(L, T, R, B)` signature (`< 5%` clean active frames and uniform aspect), Fidelis emits a single global repair line. Otherwise, unique `(L, T, R, B, dead_mask)` profiles are sorted by frame count and mapped to `ConditionalSelect` integer slots `1..K` (`Default 0` = untouched `last`).
- **Repair Presets (`--preset` / GUI selector)**:
  - `continuity` (default): `ContinuityFixer(left=L, top=T, right=R, bottom=B, radius=max(2, max_d+1))` for recoverable edges; automatically uses `FillMargins(...)` (or chains `FillMargins(...).ContinuityFixer(...)`) for dead/blanked edges.
  - `balance`: `BalanceBorders(cTop=T, cBottom=B, cLeft=L, cRight=R)` (chaining `FillMargins(...)` on dead edges).
  - `fillmargins`: `FillMargins(L, T, R, B)`.
- **Exports**:
  - `--conditionalreader [file|dir]`: Writes `Type int` / `Default 0` (`R <start> <end> <slot>`) by default (or `Type Bool` / `Default False` with `--cr-bool`), with a ready-to-paste `ConditionalSelect` + `ConditionalReader` usage block in the header comments.
  - `--ranges <file|dir>`: AviSynth `ReplaceFramesSimple`-compatible `<start> <end> # ...` lines.
  - `--log [file]`, `--json <file>`, and `--trace <file.csv>`: Human-readable appendable log (default `<stem>_fidelis_lines.log`), structured JSON (`tool: "lines"`, `recommended_crop`, `edges[]`, `repair_slots[]`, `dirty_ranges[]`), and per-frame CSV timeline.
