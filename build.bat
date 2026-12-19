@echo off
setlocal enabledelayedexpansion

where cl.exe >nul 2>nul
if not errorlevel 1 goto :compile

set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars32.bat"
    )
    if not defined VCVARS (
        for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -property installationPath 2^>nul`) do (
            if exist "%%i\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars32.bat"
        )
    )
)

if not defined VCVARS (
    for %%R in ("%ProgramFiles%\Microsoft Visual Studio\18" "%ProgramFiles%\Microsoft Visual Studio\2022" "%ProgramFiles(x86)%\Microsoft Visual Studio\2019") do (
        for %%E in (Enterprise Professional Community BuildTools) do (
            if not defined VCVARS (
                if exist "%%~R\%%E\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%%~R\%%E\VC\Auxiliary\Build\vcvars32.bat"
            )
        )
    )
)

if not defined VCVARS (
    echo [ERROR] Could not locate Visual Studio x86 build tools (vcvars32.bat^).
    exit /b 1
)

call "%VCVARS%"
if errorlevel 1 exit /b %errorlevel%

:compile
if not exist "%~dp0build\obj" mkdir "%~dp0build\obj"
rc /nologo /fo "%~dp0build\obj\version.res" "%~dp0src\version.rc"
if errorlevel 1 exit /b %errorlevel%

cl /nologo /std:c++20 /MT /O2 /GL /W4 /EHsc /permissive- /utf-8 /LD ^
    /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX ^
    /I"%~dp0include" /I"%~dp0src" ^
    "%~dp0src\enb_amd_fix.cpp" ^
    "%~dp0src\config\config.cpp" ^
    "%~dp0src\config\logger.cpp" ^
    "%~dp0src\window\dummy_window.cpp" ^
    "%~dp0src\window\window_mode.cpp" ^
    "%~dp0src\dx11_bridge\frame_pacer.cpp" ^
    "%~dp0src\dx11_bridge\gpu_sync.cpp" ^
    "%~dp0src\dx11_bridge\dx11_presenter.cpp" ^
    "%~dp0src\d3d9_wrapper\wrapped_d3d9.cpp" ^
    "%~dp0src\d3d9_wrapper\wrapped_device.cpp" ^
    "%~dp0src\d3d9_wrapper\wrapped_swapchain.cpp" ^
    "%~dp0src\d3d9_wrapper\managed_pool.cpp" ^
    "%~dp0build\obj\version.res" ^
    /Fe:"%~dp0build\enb_amd_fix.dll" ^
    /Fo:"%~dp0build\obj/" ^
    /link /LTCG /DEF:"%~dp0src\enb_amd_fix.def" /IMPLIB:"%~dp0build\obj\enb_amd_fix.lib" ^
    d3d11.lib dxgi.lib d3dcompiler.lib user32.lib gdi32.lib
if errorlevel 1 exit /b %errorlevel%

copy /Y "%~dp0enb_amd_fix.ini" "%~dp0build\enb_amd_fix.ini" >nul
exit /b %errorlevel%
