# Fidelis Wiki

Technical reference for **Fidelis**, a native C++23 + AVX2 + Vulkan Compute video encoding verification suite.

Each tool in the Fidelis suite has its own reference pages documenting output columns, metrics, mathematical scaling, diagnostic thresholds, and CLI usage.

## Tools

### `fidelis` (Transparency Grader CLI)

- **[Fidelis Check — Metrics, Terms & Scaling](Fidelis-Check-Metrics-and-Scaling)**  
  Definitions, native scales, calibration curves, Content Profile (`GrainRegime`) weights, temporal window pooling, JSON schema fields, and `Worst Scene Windows` diagnostic thresholds for `Score`, `Verdict Tier`, `CVVDP`, `SSIMU2(M/P5)`, `Grain`, `Shad%`, and `Peak`.
- **[CLI Reference & Workflows](CLI-Reference-and-Workflows)**  
  Commands (`fidelis check`, `fidelis info`, `fidelis update`), options (`--json`, `--log`, `--backend`, `--decoder`, `--crop`, `--nits`, sampling), pre-flight auto-crop and frame-sync checks, and exit codes.

## Reading a `fidelis check` Summary Line

```text
Rank Encode                      Score  Verdict Tier                   CVVDP SSIMU2(M/P5)  Grain  Shad%   Peak
-----------------------------------------------------------------------------------------------------------
#1   z0.mkv                      95.53  Archival / Flicker Transparent   9.842  92.6/89.3    96.4  97.2%   0.25
```

- **Higher is better**: `Score` (`0–100`), `CVVDP` (`0–10 JOD`), `SSIMU2(M/P5)` (`<= 100`), `Grain` (`0–100`).
- **Target `100.0%`**: `Shad%` (below `100%` means shadow grain loss; above `103%` indicates added shadow noise or sharpening).
- **Lower is better**: `Peak` (`0.00` is identical; higher values indicate stronger localized perceptual defects).

## Maintainer Note

The source files for this wiki live in [`wiki/`](https://github.com/Giorgi-Apriashvili/Fidelis/tree/main/wiki) on `main` and are synchronized to the GitHub Wiki automatically via `.github/workflows/wiki.yml`. Whenever a tool, metric, threshold, CLI option, or JSON field is added or changed, update the corresponding `wiki/*.md` pages in the same feature change.
