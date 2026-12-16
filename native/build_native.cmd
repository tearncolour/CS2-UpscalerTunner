@echo off
setlocal EnableDelayedExpansion

if not defined VCINSTALLDIR (
    set "VCVARS="
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" (
        for /f "usebackq tokens=*" %%I in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
            if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
    if not defined VCVARS (
        for %%P in (
            "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
            "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
            "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
            "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
        ) do (
            if not defined VCVARS if exist %%P set "VCVARS=%%~P"
        )
    )
    if not defined VCVARS (
        echo [ERROR] Could not locate MSVC 2022 x64 vcvars64.bat. Install Visual Studio 2022 Build Tools with C++ x64 workload or run from an x64 Native Tools Command Prompt.
        exit /b 1
    )
    call "!VCVARS!" >nul
    if errorlevel 1 (
        echo [ERROR] Failed to initialize MSVC 2022 x64 environment
        exit /b 1
    )
)

set "ROOT=%~dp0"
set "OUT=%ROOT%bin"
set "FGDIR=%OUT%\UpscalerTuner_FG"
set "OBJ=%ROOT%obj"
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%FGDIR%" mkdir "%FGDIR%"
if not exist "%OBJ%" mkdir "%OBJ%"

echo == Building UpscalerTunerFG.dll ==
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DUT_FG_EXPORTS ^
   /I"%ROOT%include" ^
   /I"%ROOT%bridge" ^
   /I"%ROOT%sdk\ffx\api\include" ^
   /I"%ROOT%sdk\ffx\framegeneration\include" ^
   /I"%ROOT%sdk\streamline\include" ^
   /Fo"%OBJ%\\" ^
   "%ROOT%bridge\FgLog.cpp" ^
   "%ROOT%bridge\FgConfig.cpp" ^
   "%ROOT%bridge\FgSharedResources.cpp" ^
   "%ROOT%bridge\FgBackendFsr.cpp" ^
   "%ROOT%bridge\FgBackendDlss.cpp" ^
   "%ROOT%bridge\FgProxySwapChain.cpp" ^
   "%ROOT%bridge\FgProxyFactory.cpp" ^
   "%ROOT%bridge\FgExports.cpp" ^
   /link /DLL /OPT:REF /OPT:ICF ^
   /OUT:"%FGDIR%\UpscalerTunerFG.dll" ^
   /IMPLIB:"%OBJ%\UpscalerTunerFG.lib" ^
   d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib user32.lib winmm.lib
if errorlevel 1 exit /b 1

echo == Building dxgi.dll proxy ==
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX ^
   /I"%ROOT%include" ^
   /Fo"%OBJ%\\" ^
   "%ROOT%proxy\dxgi_proxy.cpp" ^
   /link /DLL /OPT:REF /OPT:ICF ^
   /DEF:"%ROOT%proxy\dxgi.def" ^
   /OUT:"%OUT%\dxgi.dll" ^
   /IMPLIB:"%OBJ%\dxgi_proxy.lib" ^
   user32.lib
if errorlevel 1 exit /b 1

echo == Copying AMD FFX v2.4.0 and NVIDIA Streamline v2.14.16 signed runtime DLLs (if present) ==
set "MISSING_VENDOR=0"
for %%F in (
    "sdk\ffx\bin\amd_fidelityfx_loader_dx12.dll"
    "sdk\ffx\bin\amd_fidelityfx_framegeneration_dx12.dll"
    "sdk\streamline\bin\sl.interposer.dll"
    "sdk\streamline\bin\sl.common.dll"
    "sdk\streamline\bin\sl.dlss_g.dll"
    "sdk\streamline\bin\sl.reflex.dll"
    "sdk\streamline\bin\sl.pcl.dll"
    "sdk\streamline\bin\nvngx_dlssg.dll"
) do (
    if exist "%ROOT%%%~F" (
        copy /Y "%ROOT%%%~F" "%FGDIR%\" >nul || exit /b 1
    ) else (
        echo [WARN] Vendor runtime not found: native\%%~F
        set "MISSING_VENDOR=1"
    )
)
if "!MISSING_VENDOR!"=="1" (
    echo [WARN] One or more vendor SDK runtime DLLs were not found under native\sdk\*\bin\.
    echo        C++ binaries built cleanly; see native\sdk\README.md to add vendor runtimes before packaging.
)

echo == Building FgSmokeTest.dll ==
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX ^
   /I"%ROOT%include" ^
   /Fo"%OBJ%\\" ^
   "%ROOT%tests\FgSmokeTest.cpp" ^
   /link /DLL /OPT:REF /OPT:ICF ^
   /OUT:"%OUT%\FgSmokeTest.dll" ^
   d3d11.lib user32.lib
if errorlevel 1 exit /b 1

echo == Building FgDlssUnitTest.dll ==
if not exist "%OBJ%\ut" mkdir "%OBJ%\ut"
cl /nologo /utf-8 /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DUT_FG_UNIT_TEST ^
   /I"%ROOT%include" ^
   /I"%ROOT%bridge" ^
   /I"%ROOT%sdk\streamline\include" ^
   /Fo"%OBJ%\ut\\" ^
   "%ROOT%bridge\FgLog.cpp" ^
   "%ROOT%bridge\FgSharedResources.cpp" ^
   "%ROOT%bridge\FgBackendDlss.cpp" ^
   "%ROOT%tests\FgDlssUnitTest.cpp" ^
   /link /DLL /OPT:REF /OPT:ICF ^
   /OUT:"%OBJ%\ut\FgDlssUnitTest.dll" ^
   d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib user32.lib
if errorlevel 1 exit /b 1

echo == Native build succeeded ==
exit /b 0
