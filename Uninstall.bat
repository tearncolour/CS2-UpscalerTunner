@echo off
chcp 65001 >nul
setlocal EnableDelayedExpansion

echo ============================================================
echo   UpscalerTuner 卸载程序
echo ============================================================
echo.

set "MODS_DIR=%USERPROFILE%\AppData\LocalLow\Colossal Order\Cities Skylines II\Mods\UpscalerTuner"

set "GAME_DIR="
if defined CSII_INSTALLATIONPATH if exist "%CSII_INSTALLATIONPATH%\Cities2.exe" set "GAME_DIR=%CSII_INSTALLATIONPATH%"
if not defined GAME_DIR if exist "D:\SteamLibrary\steamapps\common\Cities Skylines II\Cities2.exe" set "GAME_DIR=D:\SteamLibrary\steamapps\common\Cities Skylines II"
if not defined GAME_DIR if exist "C:\Program Files (x86)\Steam\steamapps\common\Cities Skylines II\Cities2.exe" set "GAME_DIR=C:\Program Files (x86)\Steam\steamapps\common\Cities Skylines II"
if not defined GAME_DIR if exist "E:\SteamLibrary\steamapps\common\Cities Skylines II\Cities2.exe" set "GAME_DIR=E:\SteamLibrary\steamapps\common\Cities Skylines II"

if not defined GAME_DIR (
    set /p "GAME_DIR=请输入 Cities2.exe 所在目录完整路径: "
)

if exist "%MODS_DIR%" (
    echo [1/2] 移除 C# Mod: %MODS_DIR%
    rmdir /S /Q "%MODS_DIR%"
) else (
    echo [1/2] 未发现 C# Mod 目录，跳过。
)

if exist "%GAME_DIR%\dxgi.dll" (
    findstr /M /C:"UtFg_WrapDxgiFactory" "%GAME_DIR%\dxgi.dll" >nul 2>&1
    if !ERRORLEVEL! EQU 0 (
        echo [2/2] 移除本 Mod 原生代理 dxgi.dll 与 UpscalerTuner_FG...
        del /F /Q "%GAME_DIR%\dxgi.dll"
        if exist "%GAME_DIR%\dxgi.dll.bak" (
            echo       恢复原备份 dxgi.dll.bak -> dxgi.dll
            move /Y "%GAME_DIR%\dxgi.dll.bak" "%GAME_DIR%\dxgi.dll" >nul
        )
    ) else (
        echo [2/2] [安全保护] 检测到非本 Mod 的第三方 dxgi.dll，已跳过删除以防误删！
    )
)
if exist "%GAME_DIR%\UpscalerTuner_FG" (
    rmdir /S /Q "%GAME_DIR%\UpscalerTuner_FG"
)

echo.
echo [完成] UpscalerTuner 已彻底卸载。
pause
