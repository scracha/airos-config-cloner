@echo off
REM Build script for MinGW-w64 (standalone, without MSYS2 make)
REM
REM Prerequisites:
REM   - MinGW-w64 with gcc in PATH
REM   - libssh2 and libcurl development files installed
REM     (via MSYS2: pacman -S mingw-w64-x86_64-libssh2 mingw-w64-x86_64-curl)
REM
REM Usage:
REM   build_mingw.bat

if "%1"=="clean" (
    del /q *.o airos_cloner.exe 2>nul
    echo Cleaned.
    exit /b 0
)

echo Building AirOS Config Cloner (MinGW-w64)...

gcc -O2 -Wall -Wextra -mwindows -o airos_cloner.exe ^
    main.c gui.c ssh_ops.c credentials.c aircontrol2.c ping_check.c clone_logic.c ^
    -lssh2 -lcurl -lws2_32 -liphlpapi -lcrypt32 -lcomctl32

if %ERRORLEVEL% NEQ 0 (
    echo.
    echo Build FAILED.
    exit /b 1
)

echo.
echo Build successful: airos_cloner.exe
