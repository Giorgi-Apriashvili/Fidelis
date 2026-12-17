# Fidelis Wiki

Technical reference for **Fidelis**, a native C++23 + AVX2 + Vulkan Compute video encoding verification suite.

Each tool in the Fidelis suite has its own reference pages documenting output columns, metrics, mathematical scaling, diagnostic thresholds, and CLI usage.

## Tools

### `fidelis` CLI

- **[Fidelis Check — Metrics, Terms & Scaling](Fidelis-Check-Metrics-and-Scaling)**  
  Definitions, native scales, calibration curves, Content Profile (`GrainRegime`) weights, temporal window pooling, JSON schema fields, and `Worst Scene Windows` diagnostic thresholds for `Score`, `Verdict Tier`, `CVVDP`, `SSIMU2(M/P5)`, `Grain`, `Shad%`, `Peak`, and `Band`.
- **[Fidelis Band — Detection, Metrics & Scaling](Fidelis-Band-Detection-and-Scaling)**  
  Blind and reference-differential banding analysis (`fidelis band`), ITU-R BT.1886 Barten CSF 3-ribbon (`20x4 px`) edge-blocked bald-terrace staircase model, raw pixel dither/grain separation, temporal contour flicker, contiguous `[range][severity]` segmentation, AviSynth `ReplaceFramesSimple` (`--ranges`) and `ConditionalReader` (`--conditionalreader`) exports, and `--trace` CSV / `--json` schemas.
- **[CLI Reference & Workflows](CLI-Reference-and-Workflows)**  
  Commands (`fidelis check`, `fidelis band`, `fidelis info`, `fidelis gui`, `fidelis update`), options (`--json`, `--log`, `--ref`, `--threshold`, `--ranges`, `--conditionalreader`, `--trace`, `--backend`, `--decoder`, `--crop`, `--nits`, sampling), pre-flight auto-crop and frame-sync checks, and exit codes.

### `fidelis-gui` Desktop Workstation

- **[Fidelis GUI Workstation](Fidelis-GUI-Workstation)**  
  Native Windows Direct2D / DirectWrite desktop workstation (`fidelis-gui.exe`) with `Transparency Check` and `Banding & Deband Builder` tabs, pre-check and post-check Banding Category -> `ConditionalReader` (`Type int` / `Default 0`) slot mapping for AviSynth+ `ConditionalSelect`, scrubbable timelines, and built-in Frame Inspector (`Normal SDR`, `1:1 A/B` toggle & split wipe, `Histogram("luma")` 16x contour view, and `JND Heatmap`).

## Reading a `fidelis check` Summary Line

```text
Rank Encode                      Score  Verdict Tier                   CVVDP SSIMU2(M/P5)  Grain  Shad%   Peak  Band
-----------------------------------------------------------------------------------------------------------------
#1   z0.mkv                      91.85  Visually Transparent           9.842  92.6/89.3    94.8  97.2%   0.25  0.04
```

- **Higher is better**: `Score` (`0–100`), `CVVDP` (`0–10 JOD`), `SSIMU2(M/P5)` (`<= 100`), `Grain` (`0–100`).
- **Target `100.0%`**: `Shad%` (below `100%` means shadow grain loss; above `102%` indicates added shadow noise or sharpening).
- **Lower is better**: `Peak` (`0.00` is identical; higher values indicate stronger localized perceptual defects) and `Band` (`0.00` is zero encoder-introduced banding in JND units).

## Maintainer Note

The source files for this wiki live in [`wiki/`](https://github.com/Giorgi-Apriashvili/Fidelis/tree/main/wiki) on `main` and are synchronized to the GitHub Wiki automatically via `.github/workflows/wiki.yml`. Whenever a tool, metric, threshold, CLI option, or JSON field is added or changed, update the corresponding `wiki/*.md` pages in the same feature change.
