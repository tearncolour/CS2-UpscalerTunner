# Hardware Audit Reports / 实机与代码审计记录

This directory preserves historical engineering audit reports, frame-pacing measurement scripts, and diagnostic screenshots captured during `UpscalerTuner` development.

- [`2026-12-14/2.4.17.md`](2026-12-14/2.4.17.md) — `v2.4.17` RX 7900 XTX FSR Frame Generation explicit-UI scaled-resolution audit & fix verification (`UI_FALLBACK`, frame-time P95/P99, skip counters, `FollowCap`).
- [`2026-12-06/UpscalerTuner-2.4.8-审计.md`](2026-12-06/UpscalerTuner-2.4.8-%E5%AE%A1%E8%AE%A1.md) — `v2.4.8` full pipeline & ABI audit.
- [`2026-12-06/插帧深度审计续篇.md`](2026-12-06/%E6%8F%92%E5%B8%A7%E6%B7%B1%E5%BA%A6%E5%AE%A1%E8%AE%A1%E7%BB%AD%E7%AF%87.md) — Deep frame-generation pacing, color-space, and UI-separation follow-up audit.
- [`2026-12-06/UpscalerTuner-2.4.10-NVIDIA审计.md`](2026-12-06/UpscalerTuner-2.4.10-NVIDIA%E5%AE%A1%E8%AE%A1.md) — `v2.4.10` NVIDIA Streamline / DLSS-G / Reflex code & WARP audit (with [`Measure-RtxFramePacing.ps1`](2026-12-06/Measure-RtxFramePacing.ps1) helper script for RTX hardware telemetry).

> **Note on `.zip` evidence bundles**: Raw `.zip` diagnostic dumps referenced inside the historical 2026-12-06 reports (containing raw `.rgba` frame buffers and machine-specific logs) are intentionally excluded from Git via `.gitignore` to keep the open-source repository lightweight and free of local machine logs.
