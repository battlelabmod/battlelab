@echo off
rem Rebuild only ztping.exe against an already built libzt.lib. Usage: relink.cmd [x64|x86]
set ARCH=%1
if "%ARCH%"=="" set ARCH=x64
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" %ARCH% >nul || exit /b 1
set R=%~dp0..\..
set OUT=%R%\tools\bin\ztproto-%ARCH%
cl /nologo /O2 /MT /W3 /DADD_EXPORTS=1 /I"%R%\src\libzt\include" /Fo"%OUT%\obj\\" /Fe"%OUT%\ztping.exe" "%~dp0ztping.c" "%OUT%\libzt.lib" ws2_32.lib shlwapi.lib iphlpapi.lib shell32.lib advapi32.lib user32.lib || exit /b 1
echo OK: %OUT%\ztping.exe
