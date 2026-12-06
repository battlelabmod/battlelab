@echo off
rem YR QoL network test: the HOST side. Run this first, then send your friend the test ID it shows.
cd /d "%~dp0"
title YR QoL network test - HOST
echo Starting the network test (host). This takes about 10 seconds...
echo If Windows Firewall asks, click "Allow".
echo.
"%~dp0ztping.exe" "%~dp0id-host" 9994 listen
pause
