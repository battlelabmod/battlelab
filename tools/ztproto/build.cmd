@echo off
rem Prototype build of libzt + ztping with plain cl.exe (no CMake).
rem Usage: build.cmd [x64|x86]   (from the repo root; needs src\libzt cloned)
setlocal enabledelayedexpansion
set ARCH=%1
if "%ARCH%"=="" set ARCH=x64
rem vcvarsall runs vswhere.exe from PATH and says "not recognized" when the Installer folder is not on it
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" %ARCH% >nul || exit /b 1

set R=%~dp0..\..
set Z=%R%\src\libzt
set ZTO=%Z%\ext\ZeroTierOne
set LW=%Z%\ext\lwip\src
set PORT=%Z%\ext\lwip-contrib\ports\win32
set OUT=%R%\tools\bin\ztproto-%ARCH%
set OBJ=%OUT%\obj
rem Every .obj in this folder goes into libzt.lib, so it starts empty.
if exist "%OBJ%" rd /s /q "%OBJ%"
if not exist "%OBJ%" mkdir "%OBJ%"

rem Our changes to libzt (mod/engine/libzt-qol.patch). The checkout remembers the version it has, so a changed patch
rem replaces the old one.
set PATCH=%R%\mod\engine\libzt-qol.patch
set APPLIED=%Z%\.git\libzt-qol.applied
set GIT=git -c "safe.directory=*" -C "%Z%"
%GIT% apply --check --reverse "%PATCH%" 2>nul && goto patched
if exist "%APPLIED%" %GIT% apply --check --reverse "%APPLIED%" 2>nul && %GIT% apply --reverse "%APPLIED%"
%GIT% apply --whitespace=nowarn "%PATCH%" || exit /b 1
echo [patch] applied libzt-qol.patch
:patched
copy /y "%PATCH%" "%APPLIED%" >nul || exit /b 1

set INC=/I"%ZTO%" /I"%ZTO%\include" /I"%ZTO%\node" /I"%ZTO%\osdep" /I"%ZTO%\ext" /I"%ZTO%\ext\libnatpmp" /I"%ZTO%\ext\prometheus-cpp-lite-1.0\core\include" /I"%ZTO%\ext\prometheus-cpp-lite-1.0\simpleapi\include" /I"%Z%\src" /I"%Z%\include" /I"%Z%\ext\concurrentqueue" /I"%LW%\include" /I"%PORT%\include"
set COMMON=/nologo /c /O2 /MT /W0 /utf-8 /DWIN32 /D_WIN32_WINNT=0x0A00 /D_CRT_SECURE_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS
set ZTF=/DZT_SDK=1 /DZT_USE_MINIUPNPC=1 /D_USING_LWIP_DEFINITIONS_=0 /DNOMINMAX /DADD_EXPORTS=1 /DZTS_DISABLE_CENTRAL_API=1 /DMINIUPNP_STATICLIB /DNATPMP_EXPORTS /EHsc /std:c++17

echo [zt core]
cl %COMMON% %ZTF% %INC% /Fo"%OBJ%\\" "%ZTO%\node\*.cpp" "%ZTO%\osdep\OSUtils.cpp" "%ZTO%\osdep\PortMapper.cpp" || exit /b 1
echo [natpmp]
cl %COMMON% /DNATPMP_EXPORTS %INC% /Fo"%OBJ%\\" "%ZTO%\ext\libnatpmp\natpmp.c" "%ZTO%\ext\libnatpmp\wingettimeofday.c" "%ZTO%\ext\libnatpmp\getgateway.c" || exit /b 1
echo [miniupnpc]
set MU=%ZTO%\ext\miniupnpc
cl %COMMON% /DMINIUPNP_STATICLIB /DMINIUPNPC_SET_SOCKET_TIMEOUT /DMINIUPNPC_GET_SRC_ADDR /DMINIUPNPC_VERSION_STRING=\"2.0\" /DUPNP_VERSION_STRING=\"UPnP/1.1\" /DENABLE_STRNATPMPERR /DOS_STRING=\"Windows\" %INC% /Fo"%OBJ%\\" "%MU%\connecthostport.c" "%MU%\igd_desc_parse.c" "%MU%\minisoap.c" "%MU%\minissdpc.c" "%MU%\miniupnpc.c" "%MU%\miniwget.c" "%MU%\minixml.c" "%MU%\portlistingparse.c" "%MU%\receivedata.c" "%MU%\upnpcommands.c" "%MU%\upnpdev.c" "%MU%\upnperrors.c" "%MU%\upnpreplyparse.c" || exit /b 1
echo [lwip]
rem one object folder per lwIP source folder (same file names exist in ipv4 / ipv6)
for %%d in (netif api core core\ipv4 core\ipv6) do (
  set D=%%d
  set D=!D:\=_!
  if not exist "%OBJ%\lw_!D!" mkdir "%OBJ%\lw_!D!"
  set FS=
  for %%f in ("%LW%\%%d\*.c") do if /i not "%%~nxf"=="slipif.c" set FS=!FS! "%%f"
  cl %COMMON% /DLWIP_DBG_TYPES_ON=0 %INC% /Fo"%OBJ%\lw_!D!\\" !FS! || exit /b 1
)
if not exist "%OBJ%\lw_port" mkdir "%OBJ%\lw_port"
cl %COMMON% /DLWIP_DBG_TYPES_ON=0 %INC% /Fo"%OBJ%\lw_port\\" "%PORT%\sys_arch.c" || exit /b 1
echo [libzt]
if not exist "%OBJ%\zt" mkdir "%OBJ%\zt"
cl %COMMON% %ZTF% %INC% /Fo"%OBJ%\zt\\" "%Z%\src\*.cpp" || exit /b 1

echo [lib]
lib /nologo /OUT:"%OUT%\libzt.lib" "%OBJ%\*.obj" "%OBJ%\lw_netif\*.obj" "%OBJ%\lw_api\*.obj" "%OBJ%\lw_core\*.obj" "%OBJ%\lw_core_ipv4\*.obj" "%OBJ%\lw_core_ipv6\*.obj" "%OBJ%\lw_port\*.obj" "%OBJ%\zt\*.obj" || exit /b 1

echo [ztping]
cl /nologo /O2 /MT /W3 /DADD_EXPORTS=1 /I"%Z%\include" /Fo"%OBJ%\\" /Fe"%OUT%\ztping.exe" "%~dp0ztping.c" "%OUT%\libzt.lib" ws2_32.lib shlwapi.lib iphlpapi.lib shell32.lib advapi32.lib user32.lib || exit /b 1
echo OK: %OUT%\ztping.exe
