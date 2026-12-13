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
cl /nologo /MT /O2 /GL /W3 /EHsc /LD ^
    "%~dp0src\enb_amd_fix.cpp" ^
    "%~dp0src\enb_amd_fix.def" ^
    /Fe:"%~dp0build\enb_amd_fix.dll" ^
    /Fo:"%~dp0build\obj\enb_amd_fix.obj" ^
    /link /LTCG /IMPLIB:"%~dp0build\obj\enb_amd_fix.lib"
exit /b %errorlevel%
