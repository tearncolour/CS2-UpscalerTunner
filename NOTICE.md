# Notice

## Licence of this project

The source code of **Upscaler Tuner** (`CS2-UpscalerTunner`) is licensed under the **GNU Affero General Public License, version 3** ([LICENSE](LICENSE)).

No licence here grants rights to *Cities: Skylines II*, Paradox Interactive, Colossal Order, Iceflake Studios, Unity Technologies, The Naked Dev, AMD, NVIDIA, or Intel trademarks, game assets, or proprietary binaries not owned by this project.

## Third-party open-source components

### 1. Lib.Harmony (MIT License)
Referenced via NuGet (`Lib.Harmony` 2.4.2) for runtime patching of *Cities: Skylines II* managed assemblies.
- Upstream: https://github.com/pardeike/Harmony
- Licence: MIT License (Copyright © Andreas Pardeike)

### 2. AMD FidelityFX SDK v2.4.0 Headers (MIT License)
The C/C++ header files under `native/sdk/ffx/` (`ffx_api*.h`, `ffx_framegeneration*.h`) are part of the **AMD FidelityFX SDK** and remain under their original MIT License:

```text
Copyright (C) 2026 Advanced Micro Devices, Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

### 3. NVIDIA Streamline SDK v2.14.16 Headers (MIT License)
The C/C++ header files under `native/sdk/streamline/include/` (`sl*.h`) are part of the **NVIDIA Streamline SDK** and remain under their original MIT License:

```text
Copyright (c) 2022-2026 NVIDIA CORPORATION. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

## Vendor runtime binaries (excluded from Git source repository)

Prebuilt vendor-signed runtime libraries are **not** committed to this Git repository and remain governed by their respective vendor SDK licenses:

- **AMD FidelityFX SDK v2.4.0** (`amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_framegeneration_dx12.dll`) — AMD FidelityFX SDK / GPUOpen.
- **NVIDIA Streamline SDK v2.14.16 & NGX DLSS-G** (`sl.interposer.dll`, `sl.common.dll`, `sl.dlss_g.dll`, `sl.reflex.dll`, `sl.pcl.dll`, `nvngx_dlssg.dll`) — NVIDIA Streamline / NGX SDK License.

See [native/sdk/README.md](native/sdk/README.md) for instructions on obtaining and placing these official DLLs locally when building a complete distribution package.
