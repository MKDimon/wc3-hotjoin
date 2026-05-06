@echo off
REM WC3 HotJoin DLL - Build script (uses bundled i686 MinGW)

set CC=%~dp0toolchain\mingw32\bin\gcc.exe
set CFLAGS=-O2 -Wall -Wextra -Wno-unused-function -Wno-unused-variable -std=c11 -DWIN32_LEAN_AND_MEAN
set LDFLAGS=-shared -static-libgcc -lws2_32

if not exist build mkdir build

set SRCS=dllmain hotjoin natives network storm packets inject broadcast lobby_sim
set COUNT=0
set OBJS=

for %%f in (%SRCS%) do (
    set /a COUNT+=1
    echo Compiling %%f.c...
    %CC% %CFLAGS% -Isrc -c src\%%f.c -o build\%%f.o
    if errorlevel 1 goto :error
)

echo Linking hotjoin.dll...
%CC% build\dllmain.o build\hotjoin.o build\natives.o build\network.o build\storm.o build\packets.o build\inject.o build\broadcast.o build\lobby_sim.o %LDFLAGS% -o build\hotjoin.dll -Wl,--out-implib,build\libhotjoin.a
if errorlevel 1 goto :error

copy build\hotjoin.dll build\hotjoin.mix >nul

echo.
echo === Build successful ===
echo   build\hotjoin.dll  - DLL for manual loading
echo   build\hotjoin.mix  - Auto-load (place in WC3 root)
echo.
goto :eof

:error
echo.
echo === BUILD FAILED ===
exit /b 1
