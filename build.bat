@echo off
REM ---------------------------------------------------------------------------
REM xpu-top build script  (Windows 10 / 11, MSVC cl.exe or MinGW-w64 g++)
REM
REM Copyright 2026 Circulus Inc
REM ---------------------------------------------------------------------------
setlocal enabledelayedexpansion

cd /d "%~dp0"

set SRC=xpu_top.cpp
set OUT=xpu-top.exe

where cl >nul 2>nul
if %errorlevel%==0 (
    echo Building with MSVC cl.exe ...
    cl /nologo /EHsc /O2 /std:c++17 /utf-8 /DUNICODE /D_UNICODE %SRC% /Fe:%OUT% ^
       /link pdh.lib dxgi.lib dxguid.lib powrprof.lib advapi32.lib version.lib gdi32.lib
    if errorlevel 1 goto :fail
    del /q xpu_top.obj >nul 2>nul
    goto :done
)

where g++ >nul 2>nul
if %errorlevel%==0 (
    echo Building with MinGW-w64 g++ ...
    g++ -O2 -std=c++17 -Wall -Wextra -static -o %OUT% %SRC% -lpdh -ldxgi -ldxguid -lpowrprof -ladvapi32 -lole32 -lversion -lgdi32
    if errorlevel 1 goto :fail
    goto :done
)

echo ERROR: Neither cl.exe nor g++ was found in PATH.
echo   - Install Visual Studio Build Tools ("Desktop development with C++")
echo     and run this from the "x64 Native Tools Command Prompt", OR
echo   - Install MinGW-w64 and add g++.exe to PATH.
exit /b 1

:fail
echo.
echo Build FAILED.
exit /b 1

:done
echo.
echo Build succeeded: %OUT%   (Copyright 2026 Circulus Inc)
echo.
echo Quick start:
echo   %OUT%                        one snapshot, then exit
echo   %OUT% -l                     live table, 1 second refresh
echo   %OUT% -l -i 2                live table, 2 second refresh
echo   %OUT% -f csv -l -o log.csv   stream CSV to a file
echo   %OUT% -f json -l ^| your_tool stream NDJSON to another program
echo   %OUT% -h                     full help
echo.
echo Notes:
echo   * Run from Windows Terminal for the best table rendering.
echo   * GPU Engine / GPU Adapter Memory counters may return no data unless
echo     the program runs from an elevated (Administrator) command prompt.
echo   * Windows exposes no public per-adapter GPU power counter, so watts are
echo     reported as N/A on Intel and AMD adapters by design.
echo   * NVIDIA is optional and never linked: xpu-top loads nvml.dll at run time
echo     from System32 (or the NVSMI folder).  With any NVIDIA driver installed
echo     you get real watts, the enforced power cap, die temperature and board
echo     clocks - the columns WDDM itself has no interface for.  No CUDA toolkit
echo     is needed, and without a driver the binary still runs normally.
exit /b 0
