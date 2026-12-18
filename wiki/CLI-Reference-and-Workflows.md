# CLI Reference & Workflows

Command-line usage, options, pre-flight checks, and exit codes for `fidelis`.

## Commands

```powershell
fidelis check  <source> <enc1> [enc2 ...] [options]
fidelis band   <input1> [input2 ...] [options]
fidelis lines  <input1> [input2 ...] [options]
fidelis info   <input>  [--decoder auto|avs|ffmpeg|y4m]
fidelis gui    [file1 file2 ...]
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
| `--backend <auto\|vulkan\|cpu>` | `auto` | Select full Vulkan 1.3 GPU compute (planar color conversion, `CVVDP`, `SSIMULACRA2`, `GrainTexture`, `Butteraugli`, and `Banding` in `DEVICE_LOCAL` VRAM) + CPU decode/reduction, require Vulkan 1.3 (`vulkan`), or force pure CPU AVX2 (`cpu`). In `auto`, missing Vulkan 1.3 drivers or software/CPU Vulkan adapters (WARP, Lavapipe, SwiftShader) fall back to CPU AVX2; low-VRAM GPUs automatically step batch size down (`8 -> 4 -> 2 -> 1`) and fall back to CPU AVX2 with a `[WARN]` if `batch = 1` does not fit. |
| `--decoder <auto\|avs\|ffmpeg\|y4m>` | `auto` | Container decoding preference. `.avs` always uses native AviSynth+ C-API; `.y4m` uses the built-in Y4M reader; containers default to AviSynth+ `FFVideoSource` (`FFMS2`, reusing/caching `.ffindex` with in-memory read-only fallback), falling back to `L-SMASH`, `BestSource` (`cachemode=0`), and `FFmpeg Stream`. System `AviSynth.dll`, user `plugins64+`, and `ffmpeg`/`ffprobe` on `PATH` are always checked first before falling back to bundled `<exe_dir>\vendor\` copies. |
| `--start <frame>` | `0` | Zero-based starting source frame index. |
| `--frames <count>` | all | Maximum number of sampled frames to evaluate (`0` = all remaining frames). |
| `--every <stride>` | `1` | Frame sampling stride (e.g., `--every 10` evaluates every 10th frame). Note: temporal grain refresh requires consecutive frames (`stride == 1`). |
| `--threads <N>` | `0` | CPU worker thread count (`0` = all hardware threads). |
| `--crop <x:y:w:h>` | auto | Manual source crop rectangle override, bypassing automatic border detection. |
| `--nits <float>` | `100.0` | SDR reference display peak white luminance in `cd/m²` used by `CVVDP`. |
| `--no-progress` | off | Suppress the interactive stderr progress bar (useful for CI/scripts). |

---

## `fidelis band` Options

Detects luma, 4:2:0 chroma, and flickering temporal banding in one or more videos/scripts (blind mode) or isolates encoder-introduced banding against a reference source (`--ref`). Alias: `fidelis banding`.

```powershell
# Blind source/script audit with AviSynth ReplaceFramesSimple and ConditionalReader exports
fidelis band Source.avs --ranges ranges.txt --conditionalreader --log --json band.json

# Compare deband filters without a reference
fidelis band Source.avs Debanded.avs --ranges ranges_dir/ --conditionalreader cr_dir/

# Isolate encoder-introduced banding against a source and export per-frame CSV trace
fidelis band enc1.mkv enc2.mkv --ref Source.avs --threshold 1.0 --ranges intro_ranges/ --trace trace.csv
```

In addition to all common options (`--json`, `--log` defaulting to `<anchor>_fidelis_band.log`, `--backend`, `--decoder`, `--start`, `--frames`, `--every`, `--threads`, `--crop`, `--nits`, `--no-progress`), `fidelis band` accepts:

| Option | Default | Description |
| :--- | :--- | :--- |
| `--ref <source>` | off | Run reference-differential mode against `<source>` (with pre-flight auto-crop and frame-sync checks) to separate encoder-introduced banding from inherited source banding. |
| `--threshold <jnd>` | `1.00` | Entry severity threshold (in JND units) for contiguous banded frame-range detection. |
| `--ranges <file\|dir>` | off | Write detected `[start_frame end_frame]` ranges with severity/timestamp/diagnosis comments (directly compatible with AviSynth `ReplaceFramesSimple`). When `<dir>` is a directory (or multiple inputs with a directory path), writes `<stem>_fidelis_ranges.txt` per input. |
| `--conditionalreader [file\|dir]` | off | Write built-in AviSynth+ `ConditionalReader` boolean file(s) (`Type Bool` / `Default False` / `R <start> <end> True` or `<frame> True`) for `ConditionalFilter` selective debanding. Omitting the path writes `<stem>_fidelis_conditionalreader.txt` in each input's directory; passing a directory writes one file per input inside `<dir>`. Alias: `--conditional-reader`. |
| `--trace <file.csv>` | off | Write per-frame banding timeline CSV (and include `frame_trace[]` in `--json` when both flags are used). |

---

## `fidelis lines` Options

Detects `1–4 px` dirty border lines (dimmed soft-matte falloff, bright ringing overshoot, 4:2:0 chroma bleed, and dead/half-blanked scanlines) along all four active edges (`Left`, `Top`, `Right`, `Bottom`) and generates AviSynth+ repair scripts. Aliases: `fidelis borders`, `fidelis dirty-lines`.

```powershell
# Inspect an uncropped Blu-ray MKV (auto-detects mod2 Crop + dirty lines inside bars)
fidelis lines source.mkv --conditionalreader --ranges ranges.txt --log --json lines.json

# Verify a ContinuityFixer / BalanceBorders repair script against the raw source
fidelis lines raw.avs fixed.avs --no-autocrop --preset balance --trace lines_trace.csv
```

In addition to common options (`--json`, `--log` defaulting to `<stem>_fidelis_lines.log`, `--backend`, `--decoder`, `--start`, `--frames`, `--every`, `--threads`, `--crop`, `--nits`, `--no-progress`), `fidelis lines` accepts:

| Option | Default | Description |
| :--- | :--- | :--- |
| `--threshold <jnd>` | `1.00` | Border discontinuity threshold in JND units for dirty-line range segmentation. |
| `--no-autocrop` | off | Inspect outer frame edges directly without per-shot letterbox/pillarbox bar detection. |
| `--preset <continuity\|balance\|fillmargins>` | `continuity` | AviSynth+ repair filter preset (`ContinuityFixer`, `BalanceBorders`, or `FillMargins`) used in reports, JSON `repair_slots[]`, and `.avs` usage snippets. Dead scanlines automatically use `FillMargins`. |
| `--ranges <file\|dir>` | off | Write AviSynth `ReplaceFramesSimple`-compatible `<start> <end>` ranges with edge-depth and severity metadata comments. |
| `--conditionalreader [file\|dir]` | off | Write multi-slot AviSynth+ `ConditionalReader` file(s) (`Type int` / `Default 0`, grouping unique `(L, T, R, B)` edge profiles into `ConditionalSelect` slots `1..K`). Defaults to `<stem>_fidelis_lines_conditionalreader.txt`. |
| `--cr-bool` | off | Emit single-filter `Type Bool` / `Default False` entries for `--conditionalreader`. |
| `--trace <file.csv>` | off | Write per-frame border depth, JND severity, and active crop CSV trace. |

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
- **Duration & Frame-Rate Mismatch Rejection**: Comparing clips of different lengths (`|source_frames - encode_frames| > 2`, such as a full movie against a short encode snippet) or mismatched frame rates (`> 0.15 fps`) is rejected immediately as an error before decoding or indexing begins. Minor `1–2` frame container-boundary differences remain allowed with a `[WARN]` for `±2` frame sync alignment.
- **Scaling Mismatch Rejection**: If the encode was downscaled/upscaled rather than cropped (e.g., `1080p` source vs `720p` encode), pre-flight rejects the comparison with an error rather than reporting invalid numbers.
- **Frame-Sync Offset Detection**: On random-access sources (`.avs`, `.y4m`, `FFVideoSource`), pre-flight checks `±2` frame shifts around the start of the clip and warns/aligns if a constant 1–2 frame offset is detected.

---

## `fidelis gui`

Launches the sibling `fidelis-gui.exe` Windows Direct2D desktop workstation (detached from the terminal) and optionally pre-loads any specified `.avs` / `.mkv` / `.y4m` files. See [Fidelis GUI Workstation](Fidelis-GUI-Workstation) for workflow details, `ConditionalSelect` category ID mapping, and Frame Inspector shortcuts.

```powershell
fidelis gui
fidelis gui Source.avs enc1.mkv
```

---

## `fidelis update`

Checks GitHub Releases for newer versions and verifies downloads with Windows CNG SHA-256 against `SHA256SUMS.txt` before making any changes:

- `fidelis update --check` — Reports whether a newer version is available without downloading or modifying files.
- `fidelis update` — Downloads `SHA256SUMS.txt` and the matching release asset (`-setup.exe` for Inno Setup installs, `.zip` for portable installs), verifies SHA-256, and upgrades in place (refusing unverified or mismatched payloads with exit code `5`).
- Updates can also be installed directly in `fidelis-gui.exe` via the top-right `Check Update` / `Update to vX.Y.Z` button, which runs the same SHA-256 verification before closing the app, installing the upgrade, and reopening `fidelis-gui.exe`.

---

## Exit Codes

| Code | Meaning |
| :---: | :--- |
| `0` | Success (including `fidelis update` when already up to date or updated cleanly). |
| `1` | Runtime error (file not found, decoder failure, pre-flight duration/resolution/scaling mismatch, explicit `--backend vulkan` VRAM/TDR failure, or log/JSON write failure). |
| `2` | Invalid command or CLI option syntax. |
| `3` | Unsupported CPU hardware (missing required `AVX2 + FMA` instruction set support). |
| `5` | `fidelis update` failed (network/API error, missing `SHA256SUMS.txt`, SHA-256 mismatch, concurrent update lock, or install rollback). |
