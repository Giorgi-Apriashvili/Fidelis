# Project Rules for Fidelis

## 1. Mandatory Wiki Checkup on Every Feature or Behavior Change

Whenever a feature, tool, analyzer, metric, score formula, calibration breakpoint, verdict tier, Content Profile (`GrainRegime`), diagnostic label/threshold, CLI command/option, exit code, or JSON/log field is added or changed, **you MUST perform an explicit Wiki Checkup before finishing the task**:

1. Review the in-tree wiki pages under `wiki/`:
   - `wiki/Home.md` (tool index and summary overview)
   - `wiki/_Sidebar.md` (sidebar navigation grouped by tool)
   - `wiki/Fidelis-Check-Metrics-and-Scaling.md` (terms, units, ranges, calibration curves, pillar weights, JSON schema, and Worst Scene Windows diagnostic thresholds)
   - `wiki/CLI-Reference-and-Workflows.md` (commands, flags, pre-flight checks, backends, exit codes)
   - `wiki/Fidelis-GUI-Workstation.md` (desktop GUI workstation tabs, ConditionalSelect mapper, and Frame Inspector)
2. When adding a **new tool or major analyzer component** (for example, banding detection, ringing analysis, or a desktop GUI), create dedicated per-tool wiki page(s) in `wiki/` and register them in `wiki/Home.md` and `wiki/_Sidebar.md`.
3. Update `wiki/*.md` in the same feature workflow so `.github/workflows/wiki.yml` keeps `https://github.com/Giorgi-Apriashvili/Fidelis/wiki` synchronized with `main`.
4. In your final response for any feature change, explicitly state whether the wiki was updated (listing the updated pages) or confirmed already up to date.

## 2. Documentation Tone

- Write direct, matter-of-fact technical documentation across `README.md`, `wiki/*.md`, and CLI help text.
- Avoid promotional or marketing phrasing (such as "flagship", "state-of-the-art", "foolproof", "revolutionary").

## 3. Engineering, Testing & Git Constraints

- **Commit size cap**: Every git commit MUST have `insertions + deletions <= 600` lines (audit `git diff --cached --numstat` before every commit).
- **Parallel test coverage**: Maintain full unit and E2E test coverage alongside every feature or fix; `ctest --preset release --output-on-failure` must pass 100% before every code commit.
- **Native in-tree implementations**: Keep core metrics, color pipelines, crypto/update verification, and pre-flight checks 100% native in-tree C++23 with no external metric or crypto library dependencies.
- **Mandatory CI monitoring**: After every git push (commits or tags), always monitor the triggered GitHub Actions CI runs (`build`, `wiki`, etc.) to completion and report final status or diagnose/fix failures immediately.
