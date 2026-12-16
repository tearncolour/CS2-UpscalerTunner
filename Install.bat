@echo off
chcp 65001 >nul
setlocal EnableDelayedExpansion

echo ============================================================
echo   UpscalerTuner 一键安装程序（超分调优 + FSR/DLSS 插帧）
echo ============================================================
echo.

set "SRC=%~dp0"
set "MODS_DIR=%USERPROFILE%\AppData\LocalLow\Colossal Order\Cities Skylines II\Mods\UpscalerTuner"

:: 自动探测 Cities Skylines II 安装目录
set "GAME_DIR="
if defined CSII_INSTALLATIONPATH if exist "%CSII_INSTALLATIONPATH%\Cities2.exe" set "GAME_DIR=%CSII_INSTALLATIONPATH%"
if not defined GAME_DIR if exist "D:\SteamLibrary\steamapps\common\Cities Skylines II\Cities2.exe" set "GAME_DIR=D:\SteamLibrary\steamapps\common\Cities Skylines II"
if not defined GAME_DIR if exist "C:\Program Files (x86)\Steam\steamapps\common\Cities Skylines II\Cities2.exe" set "GAME_DIR=C:\Program Files (x86)\Steam\steamapps\common\Cities Skylines II"
if not defined GAME_DIR if exist "E:\SteamLibrary\steamapps\common\Cities Skylines II\Cities2.exe" set "GAME_DIR=E:\SteamLibrary\steamapps\common\Cities Skylines II"

if not defined GAME_DIR (
    set /p "GAME_DIR=未自动找到游戏目录，请输入 Cities2.exe 所在目录完整路径: "
)

if not exist "%GAME_DIR%\Cities2.exe" (
    echo [错误] 未在 "%GAME_DIR%" 找到 Cities2.exe，安装中止。
    pause
    exit /b 1
)

echo [1/2] 安装 C# Mod 到:
echo       %MODS_DIR%
if not exist "%MODS_DIR%" mkdir "%MODS_DIR%"
xcopy /E /Y /I "%SRC%Mods\UpscalerTuner\*" "%MODS_DIR%\" >nul
if errorlevel 1 (
    echo [错误] 复制 C# Mod 文件失败！
    pause
    exit /b 1
)

echo [2/2] 安装原生插帧代理（dxgi.dll + UpscalerTuner_FG）到:
echo       %GAME_DIR%
if exist "%GAME_DIR%\dxgi.dll" (
    echo [提示] 检测到游戏根目录已存在 dxgi.dll，正在备份为 dxgi.dll.bak...
    if not exist "%GAME_DIR%\dxgi.dll.bak" copy /Y "%GAME_DIR%\dxgi.dll" "%GAME_DIR%\dxgi.dll.bak" >nul
)
copy /Y "%SRC%GameRoot\dxgi.dll" "%GAME_DIR%\dxgi.dll" >nul
if not exist "%GAME_DIR%\UpscalerTuner_FG" mkdir "%GAME_DIR%\UpscalerTuner_FG"
xcopy /E /Y /I "%SRC%GameRoot\UpscalerTuner_FG\*" "%GAME_DIR%\UpscalerTuner_FG\" >nul
if errorlevel 1 (
    echo [错误] 复制原生插帧文件失败！请确认游戏未在运行中。
    pause
    exit /b 1
)

echo.
echo [完成] UpscalerTuner 已安装成功！
echo 启动游戏后进入「选项 -> 超分与插帧调优 UpscalerTuner」即可实时调节。
echo 如需卸载，请运行本目录下的 Uninstall.bat。
echo.
pause
