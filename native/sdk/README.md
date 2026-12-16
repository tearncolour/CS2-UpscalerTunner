# Native Vendor SDK Dependencies

This directory contains the **MIT-licensed C/C++ headers** from:

- **AMD FidelityFX SDK v2.4.0** (`ffx/api/include/`, `ffx/framegeneration/include/`)
- **NVIDIA Streamline SDK v2.14.16** (`streamline/include/`)

Because of repository size and third-party vendor binary licensing (see [`NOTICE.md`](../../NOTICE.md)), the **prebuilt signed runtime DLLs are excluded from Git** via `.gitignore`.

## Building without vendor DLLs

You can compile `UpscalerTunerFG.dll`, `dxgi.dll`, `FgSmokeTest.dll`, and `FgDlssUnitTest.dll` directly with `native\build_native.cmd` using only the headers checked into this repository. `FgDlssUnitTest.dll` (D3D12 WARP + mock Streamline) and `tests\RunTests.ps1` run completely offline without vendor DLLs.

## Placing official vendor DLLs (for live GPU testing & packaging)

To run live Frame Generation (`FgSmokeTest.dll` / in-game) or build a distributable release archive (`Package.ps1` / `Tools/Publish.ps1`), obtain the official signed binaries from each vendor's SDK release and place them in:

### 1. AMD FidelityFX SDK v2.4.0 (`native/sdk/ffx/bin/`)
Obtain from [GPUOpen FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK):
- `amd_fidelityfx_loader_dx12.dll`
- `amd_fidelityfx_framegeneration_dx12.dll`

### 2. NVIDIA Streamline SDK v2.14.16 (`native/sdk/streamline/bin/`)
Obtain from [NVIDIA RTX Streamline](https://github.com/NVIDIA-RTX/Streamline) (production-signed release package):
- `sl.interposer.dll`
- `sl.common.dll`
- `sl.dlss_g.dll`
- `sl.reflex.dll`
- `sl.pcl.dll`
- `nvngx_dlssg.dll`

Once placed, `native\build_native.cmd` automatically copies them into `native\bin\UpscalerTuner_FG\`, and `Package.ps1` / `Tools\Publish.ps1` will bundle them into `FGPayload\*.payload`.
