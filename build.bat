@echo off
rem Compiles into bin\. Needs MinGW-w64 from MSYS2, in the PATH or in C:\msys64.
setlocal
cd /d "%~dp0"
where g++ >nul 2>nul || set "PATH=C:\msys64\mingw64\bin;%PATH%"
set APP=bin\WallpaperCuttlefish
if not exist bin mkdir bin
set FLAGS=-std=c++17 -Os -flto -s -static -municode -mwindows -Wall -Wextra -Wno-unknown-pragmas -fno-exceptions -fno-rtti ^
 -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-threadsafe-statics ^
 -Wl,--gc-sections -Wl,--dynamicbase -Wl,--high-entropy-va -Wl,--nxcompat ^
 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A000008

for %%R in (main player) do windres -I src src\%%R.rc bin\%%R.o || exit /b 1
g++ %FLAGS% src\main.cpp bin\main.o -o %APP%.exe -lgdi32 -ladvapi32 -ldwmapi || exit /b 1
g++ %FLAGS% src\player.cpp bin\player.o -o %APP%.Player.exe ^
 -lgdi32 -ldwmapi -ld3d11 -ldxgi -ldcomp -lmfplat -lmfreadwrite -lmfuuid -lole32 -luuid || exit /b 1
del /q bin\*.o
for %%F in (%APP%*) do echo %%~nxF  %%~zF bytes
