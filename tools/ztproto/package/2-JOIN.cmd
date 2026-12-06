@echo off
rem YR QoL network test: the FRIEND side. The host must already be running 1-HOST.
cd /d "%~dp0"
title YR QoL network test - JOIN
:ask
set HOSTID=
set /p HOSTID=Type the test ID your friend sent you (10 letters/numbers), then press Enter: 
if "%HOSTID%"=="" goto ask
echo.
echo Testing the connection for about 1 minute. If Windows Firewall asks, click "Allow".
echo.
"%~dp0ztping.exe" "%~dp0id-join" 9995 ping %HOSTID% 200 > "%~dp0result.txt" 2>&1
type "%~dp0result.txt" | findstr /b /c:"RESULT" /c:"first reply" /c:"ERROR"
echo.
echo Done. Please send the file result.txt (in this folder) back to your friend.
if not defined YRQOL_TEST explorer /select,"%~dp0result.txt"
pause
