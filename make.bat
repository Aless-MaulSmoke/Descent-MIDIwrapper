@echo off
rem make.bat  -  Builds the 32-bit winmm.dll (finds Visual C++ by itself).
rem
rem Part of: DOSBox Digital OST Wrapper
rem Credits: Aless (MaulSmoke) - project management and code review
rem          Gemini            - alpha version
rem          Claude Code       - final version
rem Created: 2026-12-06   Last modified: 2026-12-07
rem License: MIT (see the LICENSE file)

rem ============================================================
rem  Builds the 32-bit winmm.dll proxy.
rem  Just run it (double-click or from any cmd prompt): it finds
rem  Visual C++ by itself and sets up the x86 environment.
rem  Needs: third_party\miniaudio.h, miniz.h, miniz.c, stb_vorbis.c
rem ============================================================
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

rem Keep the window open when launched by double-click
set "PAUSE_END="
echo %cmdcmdline% | find /i "%~0" >nul && set "PAUSE_END=1"

rem ---- 1. third-party files present? ----
set "MISSING="
for %%F in (miniaudio.h miniz.h miniz.c stb_vorbis.c) do if not exist "third_party\%%F" set "MISSING=!MISSING! %%F"
if defined MISSING (
    echo [ERROR] Missing in third_party\:!MISSING!
    goto :fail
)

rem ---- 2. is an x86 MSVC environment already active? ----
set "NEED_VCVARS=1"
where cl >nul 2>nul
if not errorlevel 1 if /i "%VSCMD_ARG_TGT_ARCH%"=="x86" set "NEED_VCVARS=0"
if "%NEED_VCVARS%"=="0" goto :compile

rem ---- 3. locate vcvarsall.bat (vswhere -> known folders -> VS2015) ----
echo [make] Locating Visual C++ build tools...
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" call :find_with_vswhere
if not defined VCVARS call :find_known_paths
if not defined VCVARS if defined VS140COMNTOOLS if exist "%VS140COMNTOOLS%..\..\VC\vcvarsall.bat" set "VCVARS=%VS140COMNTOOLS%..\..\VC\vcvarsall.bat"
if not defined VCVARS (
    echo [ERROR] Visual C++ build tools not found.
    echo         Install "Build Tools for Visual Studio" with the "Desktop development with C++" workload.
    goto :fail
)
echo [make] Using: !VCVARS!
call "!VCVARS!" x86 >nul
if errorlevel 1 (
    echo [ERROR] vcvarsall.bat x86 failed.
    goto :fail
)

rem ---- 4. compile ----
:compile
where cl >nul 2>nul
if errorlevel 1 (
    echo [ERROR] cl.exe not found after environment setup.
    goto :fail
)
rem Language-independent arch check (the cl banner is localized: "for x86" / "para x86")
set "ARCH_OK=0"
if /i "%VSCMD_ARG_TGT_ARCH%"=="x86" set "ARCH_OK=1"
if "%ARCH_OK%"=="0" cl 2>&1 | findstr /c:"x86" >nul && set "ARCH_OK=1"
if "%ARCH_OK%"=="0" (
    echo [ERROR] The active compiler is not the 32-bit ^(x86^) one.
    echo         Run make.bat from a plain cmd window instead of an x64 Native Tools prompt.
    goto :fail
)

if not exist build mkdir build
set "DEFS=/DMA_NO_ENCODING /DMA_NO_GENERATION /DMA_NO_WINMM /DSTB_VORBIS_NO_STDIO"

where rc >nul 2>nul
if errorlevel 1 (
    echo [ERROR] rc.exe not found. Install the "Windows SDK" component of the Visual C++ Build Tools.
    goto :fail
)
echo [make] Compiling the version resource...
rc /nologo /I. /fo build\winmm.res winmm.rc
if errorlevel 1 goto :fail

echo [make] Compiling...
cl /nologo /O2 /MT /LD /Zi /I. %DEFS% /Fobuild\ /Fdbuild\vc.pdb ^
   midi_core.c ost_pack.c audio_player.c audio_impl.c backend_win32.c winmm_thunks.c ^
   third_party\miniz.c build\winmm.res ^
   winmm.def /Fe:winmm.dll ^
   /link user32.lib /DEBUG /PDB:build\winmm.pdb /MAP:build\winmm.map /OPT:REF /OPT:ICF /PDBALTPATH:%%_PDB%%
if errorlevel 1 goto :fail

echo.
echo [make] OK  -^>  %~dp0winmm.dll
if defined PAUSE_END pause
endlocal & exit /b 0

:fail
echo.
echo [make] BUILD FAILED
if defined PAUSE_END pause
endlocal & exit /b 1

:find_with_vswhere
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if exist "%%i\VC\Auxiliary\Build\vcvarsall.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvarsall.bat"
)
exit /b 0

:find_known_paths
for %%R in ("%ProgramFiles%" "%ProgramFiles(x86)%") do (
    for %%Y in (2022 2019 2017) do (
        for %%E in (BuildTools Community Professional Enterprise) do (
            if not defined VCVARS if exist "%%~R\Microsoft Visual Studio\%%Y\%%E\VC\Auxiliary\Build\vcvarsall.bat" set "VCVARS=%%~R\Microsoft Visual Studio\%%Y\%%E\VC\Auxiliary\Build\vcvarsall.bat"
        )
    )
)
exit /b 0
