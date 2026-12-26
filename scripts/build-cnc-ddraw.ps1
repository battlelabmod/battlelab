<#
.SYNOPSIS
  Builds our display layer (src/ddraw, started from cnc-ddraw v7.1.0.0) into tools/bin/cnc-ddraw-qol/ddraw.dll.
  setup.ps1 -Apply then installs it.

.DESCRIPTION
  The display layer: borderless fullscreen or a resizable window (Alt+Enter), scaled to the screen. Stock cnc-ddraw
  can't scale YR's menus: they are real Win32 dialogs, so it either stops scaling while one is open or the clicks
  miss. Our source adds, among others:
    - fixchilds=5: keep scaling, send mouse input to the dialog control under the cursor (after
      robnadin/cnc-ddraw-ra2, MIT), and re-set YR's sliders once laid out so their thumbs aren't drawn
      at their DPI-scaled creation width;
    - WM_APP+151: write the game's frame buffer to Screenshots\yrqol-capture.bmp (yrbot screenshots);
    - WM_APP+153/154: record the frame buffer to Screenshots\yrqol-rec.raw (website video loops, docs/testing/video-loops.md);
    - the hook placer (src/hookplace.c) that replaced Syringe.
  Since 2026-12-11 the source is tracked in src/ddraw and edited there directly (where it came from:
  src/ddraw/UPSTREAM.md). There is no patch file and no clone any more.

  Needs the same Visual Studio 2022 Build Tools as scripts/build-phobos.ps1.

.EXAMPLE
  pwsh scripts/build-cnc-ddraw.ps1                 # build Release|Win32
#>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
# Build from a mapped drive letter, so this PC's folder names stay out of the binaries.
. (Join-Path $PSScriptRoot 'neutral-drive.ps1')
if (Invoke-FromNeutralDrive $PSCommandPath $PSBoundParameters) { return }
$Root     = Split-Path $PSScriptRoot -Parent
$Src      = Join-Path $Root 'src/ddraw'
$OutDir   = Join-Path $Root 'tools/bin/cnc-ddraw-qol'

function Info($m) { Write-Host "==> $m" -ForegroundColor Cyan }
if (-not (Test-Path (Join-Path $Src 'cnc-ddraw.vcxproj'))) { throw "no $Src\cnc-ddraw.vcxproj: the display layer's source is tracked in src/ddraw" }

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'Visual Studio Build Tools not found (no vswhere.exe). See scripts/build-phobos.ps1 for the winget command.' }
$msbuild = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild with the C++ x86/x64 tools not found. Add the VCTools workload in the VS Installer.' }

# The solution names its platform "x86", so build the project directly (Release|Win32).
$null = Clear-BuiltElsewhere (Join-Path $Src 'bin/Release')
# What this build is made from, noted next to the DLL: package-release.ps1 refuses one that isn't the release's.
$Sources = & python -I (Join-Path $PSScriptRoot 'built-from.py') before ddraw
if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
Info "build cnc-ddraw (Release|Win32) with $msbuild"
& $msbuild (Join-Path $Src 'cnc-ddraw.vcxproj') /m /nologo /v:minimal /p:Configuration=Release /p:Platform=Win32 "/p:SolutionDir=$Src\"
if ($LASTEXITCODE) { throw "MSBuild failed ($LASTEXITCODE)" }
Set-BuiltFrom (Join-Path $Src 'bin/Release')

New-Item -ItemType Directory -Force $OutDir | Out-Null
Copy-Item (Join-Path $Src 'bin/Release/ddraw.dll') $OutDir -Force
# The default ddraw.ini (setup.ps1 and the installer start from it): the text ddraw.dll itself writes, taken from
# src/ddraw/src/config.c. The cnc-ddraw release zip no longer supplies it (since 0.3.0).
& python -I (Join-Path $PSScriptRoot 'ddraw-default-ini.py') --out (Join-Path $OutDir 'ddraw.ini')
if ($LASTEXITCODE) { throw "ddraw-default-ini.py failed ($LASTEXITCODE)" }
& python -I (Join-Path $PSScriptRoot 'built-from.py') note ddraw $Sources
if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
$hash = (Get-FileHash (Join-Path $OutDir 'ddraw.dll') -Algorithm SHA256).Hash
Info "built tools/bin/cnc-ddraw-qol/ddraw.dll (SHA-256 $hash). Run: pwsh scripts/setup.ps1 -Apply"
