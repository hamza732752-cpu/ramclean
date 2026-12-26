@echo off
setlocal
cd /d "%~dp0"

where g++ >nul 2>nul
if errorlevel 1 (
    echo g++ not found in PATH - install MinGW-w64 or run from a Developer Prompt.
    exit /b 1
)
where windres >nul 2>nul
if errorlevel 1 (
    echo windres not found in PATH - install MinGW-w64.
    exit /b 1
)

g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -static ramclean.cpp -o ramclean.exe -lpsapi -ladvapi32 -lntdll -luser32
if errorlevel 1 exit /b 1

windres ramclean.rc -O coff -o ramclean_res.o
if errorlevel 1 exit /b 1

g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -static -mwindows ramclean_ui.cpp ramclean_res.o -o ramclean_ui.exe -lpsapi -ladvapi32 -lntdll -lgdiplus -ldwmapi -lgdi32 -luser32 -lole32 -lwinmm
if errorlevel 1 exit /b 1

echo built ramclean.exe and ramclean_ui.exe
