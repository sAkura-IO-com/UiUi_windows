@echo off
rem Builds (incrementally) and launches KitGallery, UiUi's native Windows gallery. Arguments are
rem passed through to KitGallery.exe (for example: run_windows.bat --component=Text --appearance=dark).
setlocal EnableExtensions
cd /d "%~dp0"

rem Find the MSVC toolchain if the shell is not already a Developer Command Prompt.
where cl >nul 2>nul
if not errorlevel 1 goto :have_msvc

set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VSINSTALL=%%i"
)
if defined VSINSTALL if exist "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (
    for %%d in (
        "%ProgramFiles%\Microsoft Visual Studio\2022\*"
        "%ProgramFiles%\Microsoft Visual Studio\18\*"
        "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\*"
        "%ProgramFiles(x86)%\Microsoft Visual Studio\2019\*"
    ) do (
        if not defined VCVARS if exist "%%~fd\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%~fd\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS (
    echo Visual Studio with the C++ tools was not found. Open a Developer Command Prompt and run this script there.
    exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1

:have_msvc
if not exist "External\IPR\CMakeLists.txt" (
    python script\fetch_ipr.py || exit /b 1
)
if not exist ".build\win\build.ninja" (
    cmake -S . -B .build\win -G Ninja -DCMAKE_BUILD_TYPE=Release -DIPR_WEBGPU=ON -DUIUI_BUILD_TESTS=ON || exit /b 1
)
cmake --build .build\win --target KitGalleryWin32
if errorlevel 1 (
    if not exist ".build\win\KitGallery.exe" exit /b 1
    echo Could not relink KitGallery.exe ^(it may be running^); launching the existing build.
)
start "" ".build\win\KitGallery.exe" %*
endlocal
