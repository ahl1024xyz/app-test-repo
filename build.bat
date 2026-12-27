@echo off
setlocal

if not exist dpkg\build mkdir dpkg\build

if exist "%ProgramFiles%\LLVM\bin\clang.exe" (
    "%ProgramFiles%\LLVM\bin\clang.exe" -std=c11 -D_CRT_SECURE_NO_WARNINGS src\dpkg.c -o dpkg\build\dpkg.exe
    if errorlevel 1 exit /b 1
    "%ProgramFiles%\LLVM\bin\clang.exe" -std=c11 -D_CRT_SECURE_NO_WARNINGS src\apt.c -ladvapi32 -lole32 -lurlmon -o dpkg\build\apt.exe
    if errorlevel 1 exit /b 1
    echo Built: dpkg\build\dpkg.exe and dpkg\build\apt.exe
    exit /b 0
)

where cmake >nul 2>nul
if not errorlevel 1 (
    cd /d dpkg\build
    cmake ..\.. -G "Ninja"
    if errorlevel 1 exit /b 1
    cmake --build .
    if errorlevel 1 exit /b 1
    echo Built: dpkg\build\dpkg.exe
    exit /b 0
)

echo error: LLVM clang or CMake not found.
exit /b 1
