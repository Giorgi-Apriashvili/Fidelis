# CLI Reference & Workflows

Command-line usage, options, pre-flight checks, and exit codes for `fidelis`.

## Commands

```powershell
fidelis check  <source> <enc1> [enc2 ...] [options]
fidelis info   <input>  [--decoder auto|avs|ffmpeg|y4m]
fidelis update [--check]
fidelis --version
fidelis --help
```

---

## `fidelis check` Options

Grades one or more candidate encodes against a single reference source in one pass (decoding the source once and sharing source features across encodes).

| Option | Default | Description |
| :--- | :--- | :--- |
| `--json <file>` | off | Write full structured metrics, warnings, and up to 5 worst scene windows per encode to `<file>`. |
| `--log [file]` | off | Write the human-readable report to `<source_dir>/<sourcename>_fidelis_check.log` (or `<file>`, or `<dir>/<sourcename>_fidelis_check.log` if a directory is given). Appends with a blank separator line if the file already exists. |
| `--backend <auto\|vulkan\|cpu>` | `auto` | Select full Vulkan 1.3 GPU compute (planar color conversion, `CVVDP`, `SSIMULACRA2`, `GrainTexture`, and `Butteraugli` in `DEVICE_LOCAL` VRAM) + CPU decode/reduction, require Vulkan, or force pure CPU AVX2. On Windows systems without `vulkan-1.dll`, `auto` falls back cleanly to CPU AVX2. |
| `--decoder <auto\|avs\|ffmpeg\|y4m>` | `auto` | Container decoding preference. `.avs` always uses native AviSynth+ C-API; `.y4m` uses the built-in Y4M reader; containers try AviSynth+ (`BestSource` with `cachemode=0`, `L-SMASH`, `FFMS2`) then fall back to `FFmpeg Stream`. |
| `--start <frame>` | `0` | Zero-based starting source frame index. |
| `--frames <count>` | all | Maximum number of sampled frames to evaluate (`0` = all remaining frames). |
| `--every <stride>` | `1` | Frame sampling stride (e.g., `--every 10` evaluates every 10th frame). Note: temporal grain refresh requires consecutive frames (`stride == 1`). |
| `--threads <N>` | `0` | CPU worker thread count (`0` = all hardware threads). |
| `--crop <x:y:w:h>` | auto | Manual source crop rectangle override, bypassing automatic border detection. |
| `--nits <float>` | `100.0` | SDR reference display peak white luminance in `cd/m²` used by `CVVDP`. |
| `--no-progress` | off | Suppress the interactive stderr progress bar (useful for CI/scripts). |

---

## `fidelis info`

Inspects a source script or media container without running a comparison:

```powershell
fidelis info Source.avs
```

Reports:
- `Input` — Input path.
- `Backend` — Resolved decoder backend.
- `Video` — Dimensions, frame rate, frame count, and bit depth.
- `Color` — Matrix (`BT.709`, `BT.601`, `BT.2020`, `RGB`, or `Auto`) and range (`Limited` / `Full`) read from AviSynth+ v8+ ITU-T H.273 frame properties (`_Matrix`, `_Transfer`, `_Primaries`, `_ColorRange`) or container metadata.
- `Profile` — Detected `GrainRegime` (`Clean Digital`, `Fine Grain`, `Medium Film Grain`, or `Heavy 35mm Film Grain`) and frame-0 `grain sigma`.

---

## Pre-Flight Alignment & Crop Checks

Before grading starts, `fidelis check` runs pre-flight verification for each encode against the source:

- **Automatic Letterbox / Pillarbox Crop**: When the source is larger than the encode (for example, an uncropped Blu-ray `.mkv` compared against a cropped encode), Fidelis detects black borders, checks whether the active cropped region spatially matches the encode, applies a zero-copy `CropRect` subview to the source, and prints a `[WARN]` line in console, `--log`, and `--json`.
- **Scaling Mismatch Rejection**: If the encode was downscaled/upscaled rather than cropped (e.g., `1080p` source vs `720p` encode), pre-flight rejects the comparison with an error rather than reporting invalid numbers.
- **Frame-Sync Offset Detection**: On random-access sources (`.avs`, `.y4m`, `BestSource`), pre-flight checks `±2` frame shifts around the start of the clip and warns/aligns if a constant 1–2 frame offset is detected.

---

## `fidelis update`

Checks GitHub Releases for newer versions and verifies downloads with Windows CNG SHA-256 against `SHA256SUMS.txt` before making any changes:

- `fidelis update --check` — Reports whether a newer version is available without downloading or modifying files.
- `fidelis update` — Downloads `SHA256SUMS.txt` and the matching release asset (`-setup.exe` for Inno Setup installs, `.zip` for portable installs), verifies SHA-256, and upgrades in place (refusing unverified or mismatched payloads with exit code `5`).

---

## Exit Codes

| Code | Meaning |
| :---: | :--- |
| `0` | Success (including `fidelis update` when already up to date or updated cleanly). |
| `1` | Runtime error (file not found, decoder failure, pre-flight resolution/scaling mismatch, or log/JSON write failure). |
| `2` | Invalid command or CLI option syntax. |
| `5` | `fidelis update` failed (network/API error, missing `SHA256SUMS.txt`, SHA-256 mismatch, concurrent update lock, or install rollback). |
