@echo off
rem Uso: build.bat [release|dev|test]
rem   release: GameTune.exe, pede permissao de administrador
rem   dev:     sem elevacao e com dados em pasta local, para testar telas
rem   test:    testes do motor (o registro real nao e alterado)
setlocal
cd /d "%~dp0"
set MODE=%1
if "%MODE%"=="" set MODE=release
if not defined VSCMD_VER (
  for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VS=%%i
)
if defined VS call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
set OBJ=build\%MODE%
if not exist %OBJ% mkdir %OBJ%
if not exist dist mkdir dist
rem Shaders da cena do benchmark, embutidos no executavel
if not exist %OBJ%\shaders mkdir %OBJ%\shaders
for %%s in (vsFull vsMesh vsShadow vsRain vsHolo) do fxc /nologo /O3 /T vs_5_0 /E %%s /Vn k_%%s /Fh %OBJ%\shaders\%%s.h src\scene.hlsl >nul || exit /b 1
for %%s in (psTex psG psAo psAoBlur psLight psComp psRain psHolo psDown psUp psTone psFxaa psBlit psHud) do fxc /nologo /O3 /T ps_5_0 /E %%s /Vn k_%%s /Fh %OBJ%\shaders\%%s.h src\scene.hlsl >nul || exit /b 1
for %%s in (vsBody vsBodyShadow) do fxc /nologo /O3 /T vs_5_0 /E %%s /Vn k_%%s /Fh %OBJ%\shaders\%%s.h src\people.hlsl >nul || exit /b 1
fxc /nologo /O3 /T ps_5_0 /E psBody /Vn k_psBody /Fh %OBJ%\shaders\psBody.h src\people.hlsl >nul || exit /b 1
set LIBS=user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib d3d11.lib dxgi.lib d3dcompiler.lib d2d1.lib dwrite.lib dwmapi.lib powrprof.lib iphlpapi.lib wtsapi32.lib ntdll.lib dxguid.lib taskschd.lib oleaut32.lib pdh.lib
set FLAGS=/nologo /std:c++20 /EHsc /O2 /MT /W4 /utf-8 /permissive- /MP /GS /guard:cf /DUNICODE /D_UNICODE /I%OBJ%\shaders
set CORE=src\util.cpp src\nvidia.cpp src\system.cpp src\tweaks.cpp src\sensors.cpp src\fps.cpp src\scene.cpp src\parts.cpp src\bench.cpp src\overlay.cpp src\lab.cpp
if "%MODE%"=="test" (
  cl %FLAGS% /DVF_DEV /Fo%OBJ%\ /Fe%OBJ%\tests.exe %CORE% tests\tests.cpp /link /guard:cf %LIBS% || exit /b 1
  exit /b 0
)
set MANIFEST=release.manifest
set OUT=dist\GameTune.exe
if "%MODE%"=="dev" (
  set FLAGS=%FLAGS% /DVF_DEV
  set MANIFEST=dev.manifest
  set OUT=%OBJ%\GameTune-dev.exe
)
rc /nologo /i res /fo %OBJ%\app.res res\app.rc || exit /b 1
cl %FLAGS% /Fo%OBJ%\ /Fe%OUT% %CORE% src\main.cpp %OBJ%\app.res /link /guard:cf /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:NO /MANIFESTINPUT:res\%MANIFEST% %LIBS% || exit /b 1
