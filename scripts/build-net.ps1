<#
.SYNOPSIS
  Builds the Battle Lab network layer (our wsock32.dll, x86, libzt inside) from mod/engine/net
  -> tools/bin/net-qol/wsock32.dll, plus the test bridge tools/bin/net-qol/ztbridge.exe (tools/netpeer/ztbridge.c).
  Design in docs/MULTIPLAYER-ONLINE.md.
  setup.ps1 -Apply installs the DLL. libzt (src/libzt, pinned in tools/manifest.json) is built once by
  tools/ztproto/build.cmd x86, with our mod/engine/libzt-qol.patch, when tools/bin/ztproto-x86/libzt.lib is missing or
  older than the patch (-Libzt rebuilds it).
#>
param([switch]$Libzt)
$ErrorActionPreference = 'Stop'
# Build from a mapped drive letter, so this PC's folder names stay out of the binaries and Phobos.pdb.
. (Join-Path $PSScriptRoot 'neutral-drive.ps1')
if (Invoke-FromNeutralDrive $PSCommandPath $PSBoundParameters) { return }
$Root = Split-Path $PSScriptRoot -Parent
$Src  = Join-Path $Root 'mod\engine\net'
$Out  = Join-Path $Root 'tools\bin\net-qol'
$Obj  = Join-Path $Out 'obj'
$ZtLib = Join-Path $Root 'tools\bin\ztproto-x86\libzt.lib'
$ZtPatch = Join-Path $Root 'mod\engine\libzt-qol.patch'
$ZtInc = Join-Path $Root 'src\libzt\include'
$ZtoDir = Join-Path $Root 'src\libzt\ext\ZeroTierOne'
$ZtOut = Split-Path $ZtLib -Parent
if (Clear-BuiltElsewhere $ZtOut) { $Libzt = $true }   # libzt.lib carries lwIP's __FILE__ paths into wsock32.dll
New-Item -ItemType Directory -Force $Obj | Out-Null

if ($Libzt -or -not (Test-Path $ZtLib) -or -not (Test-Path (Join-Path $ZtOut 'built-from-libzt.json')) -or (Get-Item $ZtLib).LastWriteTime -lt (Get-Item $ZtPatch).LastWriteTime) {
  if (-not (Test-Path $ZtInc)) { throw 'src/libzt is missing: clone it (tools/manifest.json, libzt) first' }
  Write-Host '==> building libzt (x86, a few minutes)'
  & cmd /c "`"$(Join-Path $Root 'tools\ztproto\build.cmd')`" x86"
  if ($LASTEXITCODE) { throw "libzt build failed ($LASTEXITCODE)" }
  Set-BuiltFrom $ZtOut
  # build.cmd puts the patch into the checkout itself, so the state after it is the one that was built.
  $ZtSources = & python -I (Join-Path $PSScriptRoot 'built-from.py') before libzt
  if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
  & python -I (Join-Path $PSScriptRoot 'built-from.py') note libzt $ZtSources
  if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
}

# What this build is made from, noted next to the DLL: package-release.ps1 refuses one that isn't the release's.
$Sources = & python -I (Join-Path $PSScriptRoot 'built-from.py') before net
if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }

$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'
$libs = 'ws2_32.lib mswsock.lib bcrypt.lib shlwapi.lib iphlpapi.lib shell32.lib advapi32.lib user32.lib'
# A batch file: the repo path has an apostrophe, which a one-line cmd /c string mangles.
$bat = Join-Path $Obj 'build.cmd'
@"
@echo off
rem vcvarsall runs vswhere.exe from PATH and says "not recognized" when the Installer folder is not on it
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "$vcvars" x86 >nul || exit /b 1
rem /MAP files (obj\): scripts/threaddump.py names our functions in a stalled test's stacks
rem ztid.cpp (friend keys) uses ZeroTierOne's own C++ inside libzt.lib
cl /nologo /c /O2 /MT /W3 /utf-8 /EHsc /std:c++17 /DWIN32 /D_WIN32_WINNT=0x0A00 /DZT_SDK=1 /DNOMINMAX /DADD_EXPORTS=1 /I"$ZtoDir" /I"$ZtoDir\include" /I"$ZtoDir\node" /I"$ZtoDir\osdep" /Fo"$Obj\ztid.obj" "$Src\ztid.cpp" || exit /b 1
cl /nologo /LD /O2 /MT /W3 /utf-8 /DADD_EXPORTS=1 /I"$ZtInc" /Fo"$Obj\\" "$Src\yrqolnet.c" "$Src\savexfer.c" "$Src\mapxfer.c" "$Src\packxfer.c" "$Src\zt.c" "$Obj\ztid.obj" /link /NOLOGO /DEF:"$Src\wsock32.def" "$ZtLib" $libs /OUT:"$Out\wsock32.dll" /IMPLIB:"$Obj\wsock32.lib" /MAP:"$Obj\wsock32.map" || exit /b 1
if not exist "$Obj\bridge" mkdir "$Obj\bridge"
rem ZT_BRIDGE: zt.c's test-only calls (zt_test_send_node), built into the bridge, never into the game's DLL
cl /nologo /O2 /MT /W3 /utf-8 /DADD_EXPORTS=1 /DZT_BRIDGE=1 /I"$ZtInc" /I"$Src" /Fo"$Obj\bridge\\" /Fe"$Out\ztbridge.exe" "$Root\tools\netpeer\ztbridge.c" "$Src\zt.c" "$Obj\ztid.obj" "$ZtLib" $libs /link /MAP:"$Obj\ztbridge.map" || exit /b 1
"@ | Set-Content -Encoding ascii $bat
& cmd /c "`"$bat`""
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
& python -I (Join-Path $PSScriptRoot 'built-from.py') note net $Sources
if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
$h = (Get-FileHash (Join-Path $Out 'wsock32.dll') -Algorithm SHA256).Hash
Write-Host "==> built tools/bin/net-qol/wsock32.dll (SHA-256 $h) and ztbridge.exe"
