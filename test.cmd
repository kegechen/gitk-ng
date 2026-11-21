@echo off
rem Run the in-process UI tests (Qt offscreen platform: nothing is shown on the desktop and the
rem real mouse / keyboard are never used). Screenshots go to build\test-out\*.png.
rem Usage: test.cmd [QtTest options, e.g. -v2 or a test function name]
setlocal
set "ROOT=%~dp0"
if not defined QTDIR (
    for %%d in (C D) do if exist "%%d:\Qt\6.5.3\msvc2019_64\bin\qmake.exe" set "QTDIR=%%d:\Qt\6.5.3\msvc2019_64"
)
set "PATH=%QTDIR%\bin;%PATH%"
set "QT_QPA_PLATFORM=offscreen"
set "GITK_NG_TEST_OUT=%ROOT%build\test-out"
"%ROOT%build\gitk-ng-tests.exe" %*
