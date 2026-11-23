@echo off
rem Build gitk-ng (Release) into build\ and deploy gg.exe with the Qt runtime into dist\.
rem Usage: build.cmd [clean]
rem Needs Visual Studio 2022 (C++ workload) and Qt 6.5+ for MSVC 64-bit. Qt is taken from
rem %QTDIR% when set, else from C:\Qt or D:\Qt (6.5.3, msvc2019_64).
setlocal
set "ROOT=%~dp0"
set "BUILD=%ROOT%build"
set "DIST=%ROOT%dist"

if not defined QTDIR (
    for %%d in (C D) do if exist "%%d:\Qt\6.5.3\msvc2019_64\bin\qmake.exe" set "QTDIR=%%d:\Qt\6.5.3\msvc2019_64"
)
if not exist "%QTDIR%\bin\windeployqt.exe" (
    echo Qt not found: set QTDIR to e.g. C:\Qt\6.5.3\msvc2019_64
    exit /b 1
)

if /i "%~1"=="clean" (
    if exist "%BUILD%" rmdir /s /q "%BUILD%"
    if exist "%DIST%" rmdir /s /q "%DIST%"
)

rem the VS developer environment (compiler, and its bundled CMake / Ninja)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio with the C++ workload not found
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
for %%d in ("%QTDIR%\..\..\Tools\CMake_64\bin" "%QTDIR%\..\..\Tools\Ninja") do if exist "%%~d" set "PATH=%%~d;%PATH%"
set "PATH=%QTDIR%\bin;%PATH%"

if not exist "%BUILD%\build.ninja" (
    cmake -S "%ROOT%." -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="%QTDIR%" || exit /b 1
)
cmake --build "%BUILD%" || exit /b 1

if not exist "%DIST%" mkdir "%DIST%"
copy /y "%BUILD%\gg.exe" "%DIST%\" >nul || exit /b 1
rem imageformats: the picture comparison of changed image files (GIF, ICO, JPEG, SVG; PNG and BMP
rem are built in)
"%QTDIR%\bin\windeployqt.exe" --release --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime ^
    --skip-plugin-types iconengines,generic,networkinformation,tls,qmltooling,styles ^
    "%DIST%\gg.exe" >nul || exit /b 1
rem only the image plugins THIRD-PARTY-NOTICES.md names (a Qt with more of them, e.g. TIFF or WebP,
rem would otherwise ship them with their licenses unmentioned)
for %%f in ("%DIST%\imageformats\*.dll") do (
    if /i not "%%~nxf"=="qgif.dll" if /i not "%%~nxf"=="qico.dll" if /i not "%%~nxf"=="qjpeg.dll" if /i not "%%~nxf"=="qsvg.dll" del "%%f"
)
rem the C++ runtime next to the exe (app-local): no VC++ redistributable needed
for /d %%c in ("%VCToolsRedistDir%x64\Microsoft.VC*.CRT") do set "CRT=%%~c"
for %%f in (msvcp140.dll msvcp140_1.dll msvcp140_2.dll vcruntime140.dll vcruntime140_1.dll) do (
    copy /y "%CRT%\%%f" "%DIST%\" >nul || exit /b 1
)
echo built: %DIST%\gg.exe
