<#
.SYNOPSIS
  Builds the test sound recorder tools/gamerec/gamerec.cpp -> tools/bin/gamerec/gamerec.exe (x86, VS 2022 Build Tools).
  It records only gamemd.exe's own sound (Windows process loopback, Windows 10 2004+); yrbot `recstart` / `recstop`
  use it (board lxzdq0nlp84fxpav6sh5). run-tests builds it when missing.
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Out  = Join-Path $Root 'tools\bin\gamerec'
New-Item -ItemType Directory -Force $Out | Out-Null
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'
# A batch file: the repo path has an apostrophe, which a one-line cmd /c string mangles.
$bat = Join-Path $Out 'build.cmd'
@"
@echo off
call "$vcvars" x86 >nul || exit /b 1
cl /nologo /O2 /MT /W3 /utf-8 /EHsc /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /D_CRT_SECURE_NO_WARNINGS /Fo"$Out\\" /Fe"$Out\gamerec.exe" "$Root\tools\gamerec\gamerec.cpp" /link mmdevapi.lib ole32.lib || exit /b 1
"@ | Set-Content -Encoding ascii $bat
& cmd /c "`"$bat`""
if ($LASTEXITCODE) { throw "gamerec build failed ($LASTEXITCODE)" }
Write-Host "==> $Out\gamerec.exe"
