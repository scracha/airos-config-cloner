@echo off
REM Build script for MSVC with vcpkg
REM
REM Prerequisites:
REM   1. Install vcpkg: https://github.com/microsoft/vcpkg
REM   2. vcpkg install libssh2:x64-windows curl:x64-windows
REM   3. Run from a Visual Studio Developer Command Prompt
REM
REM Usage:
REM   build_msvc.bat
REM   build_msvc.bat clean

if "%1"=="clean" (
    del /q *.obj *.exe 2>nul
    echo Cleaned.
    exit /b 0
)

REM Adjust VCPKG_ROOT to your vcpkg installation
if "%VCPKG_ROOT%"=="" set VCPKG_ROOT=C:\vcpkg

set INCLUDES=/I"%VCPKG_ROOT%\installed\x64-windows\include"
set LIBPATH=/LIBPATH:"%VCPKG_ROOT%\installed\x64-windows\lib"

echo Building AirOS Config Cloner (MSVC)...

cl /O2 /W4 /nologo %INCLUDES% ^
    /Fe:airos_cloner.exe ^
    main.c gui.c ssh_ops.c credentials.c aircontrol2.c ping_check.c clone_logic.c ^
    /link %LIBPATH% ^
    ws2_32.lib iphlpapi.lib crypt32.lib comctl32.lib ^
    libssh2.lib libcurl.lib ^
    /SUBSYSTEM:WINDOWS /ENTRY:WinMainCRTStartup

if %ERRORLEVEL% NEQ 0 (
    echo.
    echo Build FAILED.
    exit /b 1
)

echo.
echo Build successful: airos_cloner.exe
echo.
echo NOTE: Ensure these DLLs are in PATH or alongside the exe:
echo   - libssh2.dll
echo   - libcurl.dll  (and its dependencies: zlib, openssl/schannel)
