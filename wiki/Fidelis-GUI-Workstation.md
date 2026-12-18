# Fidelis GUI Workstation (`fidelis-gui`)

Technical reference for `fidelis-gui.exe`, the native Windows Direct2D / DirectWrite desktop workstation for video transparency grading, banding analysis, AviSynth+ `ConditionalSelect` / `ConditionalReader` authoring, and interactive frame inspection.

![Fidelis Workstation Preview](https://raw.githubusercontent.com/Giorgi-Apriashvili/Fidelis/main/assets/fidelis-preview.png)

## Launching

- Run `fidelis-gui.exe` directly from the Start Menu (`Fidelis`) or install directory (`%USERPROFILE%\programs\fidelis\bin\`).
- Launch from a terminal with optional pre-loaded files:
  ```powershell
  fidelis gui
  fidelis gui Source.avs
  fidelis gui Source.avs enc1.mkv enc2.mkv
  ```
- Drag and drop `.avs`, `.vpy`, `.mkv`, `.mp4`, `.m2ts`, `.ts`, `.avi`, `.mov`, `.webm`, `.y4m`, or `.yuv` files onto the window at any time.
- **In-App Self-Updater**: `fidelis-gui.exe` checks GitHub Releases asynchronously on startup (set `FIDELIS_NO_AUTO_UPDATE_CHECK=1` to disable) and whenever **`Check Update`** is clicked in the top-right header. When a newer release is available, the button changes to **`Update to vX.Y.Z`**; clicking it downloads the matching installer (`-setup.exe`) or portable archive (`.zip`), verifies its Windows CNG SHA-256 digest against `SHA256SUMS.txt`, closes `fidelis-gui.exe`, applies the upgrade in the background (preserving `vendor\`), and reopens `fidelis-gui.exe` automatically.
- **Hardware & Runtime Fallbacks**: On CPUs lacking `AVX2 + FMA`, `fidelis-gui.exe` displays a native error dialog and exits cleanly before running SIMD code. In `Backend: Auto`, software Vulkan adapters are skipped, low-VRAM GPUs step batch size down (`8 -> 4 -> 2 -> 1`) or fall back cleanly to CPU AVX2 with a warning, and system AviSynth+ / `PATH` `ffmpeg` always take priority over bundled `vendor\` fallback binaries.

---

## Workspace Tabs

### 1. Transparency Check
- Accepts 1 reference source (`Source.avs` or `Source.mkv`) and 1..N candidate encodes (`enc1.mkv`, `enc2.mkv`, ...).
- Runs fast background header validation immediately on file add: clips with mismatched duration (`> 2` frames) or frame rate (`> 0.15 fps`) are flagged immediately as an `[ERROR]` in the status bar and blocked from running without triggering full-container indexing. Unindexed large containers (`> 256 MB` without an existing `.ffindex`) use lightweight single-frame preview seeks in the Frame Inspector until `RUN` is clicked, while indexed containers open directly via `FFVideoSource`.
- Runs the full Vulkan 1.3 / CPU AVX2 psychovisual grading pipeline (`CVVDP`, `SSIMULACRA2`, `GrainTexture`, `Butteraugli`, and encoder-introduced `Banding`) on a background thread with live progress, FPS, and instant cancellation (`CANCEL SCAN` or `Esc`).
- Displays ranked results (`Score`, `Verdict Tier`, `CVVDP`, `SSIMU2(M/P5)`, `Grain`, `Shad%`, `Peak`, `Band`), a scrubbable per-frame score timeline, clickable `Worst Scene Windows`, and `.log` / `.json` exports.

### 2. Banding & Deband Builder
- Accepts 1..N target clips/scripts in blind mode, or an optional reference (`--ref`) to isolate encoder-introduced banding.
- **Pre-Check `ConditionalReader` Category ID Mapping**: Before running the banding scan, assign an integer slot (`0..99`) to each banding category in the left panel:

  | Banding Category | Default ID | Meaning |
  | :--- | :---: | :--- |
  | **Dark Shadow Luma** (`< 5 cd/m²`) | `1` | Shadow-targeted deband clip (e.g., `db_dark`) |
  | **Midtone / Sky Luma** (`>= 5 cd/m²`) | `2` | Midtone/sky-targeted deband clip (e.g., `db_light`) |
  | **4:2:0 Chroma Gradient** | `2` | Chroma deband clip (reassignable to `3`, `1`, `0`, etc.) |
  | **Temporal Contour Flicker** | `1` | Flickering / GOP-pumping contour scenes |
  | **Subtle Contouring** | `1` | Localized mild contours (set to `0` to skip) |

  Setting a category (or individual range) to **`0`** omits it from the exported file so those frames stay at `Default 0` (`last`, unfiltered).
- **Post-Check Per-Range Overrides**: Every row in the Detected Ranges table displays its resolved `CR ID` with `[-]` / `[+]` buttons. After inspecting a range in the Frame Inspector, adjust its ID or change the category mapping and export immediately without re-running GPU analysis.
- **Mode Toggle (`Type int (Select)` vs `Type Bool (Filter)`)**:
  - `Type int` / `Default 0` exports `R <start> <end> <id>` (and `<frame> <id>` for single-frame hits) for multi-filter AviSynth+ `ConditionalSelect`:
    ```avisynth
    db_dark  = mt_merge(last, grain, agm())
    db_light = mt_merge(last, grain, agm(luma_scaling = 0.7))
    ConditionalSelect("st", last, db_dark, db_light)
    ConditionalReader("filter.txt", "st")
    ```
  - `Type Bool` / `Default False` exports `R <start> <end> True` for single-filter `ConditionalFilter(last, debanded, last, "IsBanded")`.
- **Exports**: `Save ConditionalReader`, `Copy .avs Snippet` (copies a ready-to-paste `ConditionalSelect` / `ConditionalFilter` + `ConditionalReader` block to the Windows clipboard), `Save ReplaceFrames` (`ReplaceFramesSimple`), `Save Log`, `Save JSON`, and `Save CSV`.

### 3. Dirty Lines
- Accepts 1..N videos or AviSynth+ scripts (for example, an uncropped Blu-ray `.mkv`, a pre-cropped `source.avs`, or `raw.avs` alongside `fixed.avs` to verify repairs).
- Controls on the left rail include `Active Borders` (`Auto-detect bars` vs `Outer frame`), `Threshold (JND)`, `Repair Preset` (`ContinuityFixer`, `BalanceBorders`, `FillMargins`), `ConditionalReader` mode (`Type int (Select)` vs `Type Bool (Filter)`), variable name (`dl`), and live deduplicated `Slot 1..K -> (L, T, R, B)` profile previews.
- Displays ranked Border Cleanliness scores (`0–100`), detected active crop, global-vs-selective repair summary, a scrubbable dirty-line timeline, clickable `Detected Dirty-Line Ranges` with per-range `CR ID [-][+]` overrides, and `Save ConditionalReader`, `Copy .avs Fix`, `Save ReplaceFrames`, `Save Log`, `Save JSON`, and `Save CSV` exports.

---

## Built-In Frame Inspector

Clicking any input, ranked encode, `Worst Scene Window`, or detected range opens that frame in the hardware-accelerated Direct2D Frame Inspector.

### Viewing Modes

| Hotkey | Mode | Description |
| :---: | :--- | :--- |
| `1` | **Normal SDR** | Color-managed BT.709 / BT.601 / BT.2020 to sRGB display view (`8/10/12/16-bit` and `Float32`). |
| `2` | **A/B Compare** | Instant 1:1 `Source` <-> `Encode` comparison (auto-cropped when source is letterboxed). Press `Space` to toggle A/B or `W` for a draggable split-screen wipe. |
| `3` | **`Histogram("luma")`** | Native high-bit-depth AviSynth+ `Histogram("luma")` contour amplifier (`16x` folded triangle-wave luminance amplification) exposing subtle `1-LSB` shadow and sky banding terraces. |
| `4` | **JND Heatmap** | Overlays the `16x16` Barten-CSF Banding JND grid (or localized RGB distortion in `Check` mode) over dimmed luma (`< 0.45 JND` transparent, `0.45–1.0` teal, `1.0–2.2` amber, `>= 2.2` magenta). |
| `5` | **Edge Strips** | Simultaneously renders magnified, nearest-neighbor `0..11 px` border strips for **TOP**, **BOTTOM**, **LEFT** (rotated 90°), and **RIGHT** (rotated 90°) active borders in one stacked view with `d = 0..11` pixel rulers, color-coded dirty-row markers, active-crop banner, and live cursor `(x, y) | YCbCr | cd/m² | Edge d (ΔJND)` readout. |

### Cursor Readout & Navigation Shortcuts
Hovering over the viewport displays `(x, y) | YCbCr / RGB (native bit depth) | Display Luminance (cd/m²) | Tile JND`. At `>= 100%` zoom, the viewport automatically switches to nearest-neighbor pixel sampling so individual grain/dither pixels and quantization boundaries stay unblurred.

| Input / Hotkey | Action |
| :--- | :--- |
| Mouse Wheel | Zoom centered on cursor (`0.2x – 8.0x`) |
| Left-Drag (Viewport) | Pan image (or drag split-wipe divider when `W` is active in A/B mode) |
| Left-Drag (Timeline) | Scrub frame playhead across severity/score graph |
| `Left` / `Right` | Step `-1` / `+1` frame (`Shift` for `-24` / `+24` frames) |
| `[` / `]` | Jump to previous / next detected Banded Range or Worst Scene Window |
| `Space` | Toggle `A` (Target/Encode) <-> `B` (Source/Ref) |
| `W` | Toggle A/B split-screen wipe |
| `0` or `F` | Reset zoom to Fit |
| `Ctrl+1` | Set exact `1:1` (`100%`) pixel zoom |
| `Esc` | Exit inline text field or cancel active scan |
