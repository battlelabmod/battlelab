<#
.SYNOPSIS
  Builds our cnc-ddraw (v7.1.0.0 + the YR QoL patch) from source. setup.ps1 -Apply then installs it.

.DESCRIPTION
  cnc-ddraw is the display layer: borderless fullscreen or a resizable window (Alt+Enter), scaled to the screen.
  Stock cnc-ddraw can't scale YR's menus: they are real Win32 dialogs, so it either stops scaling while one is open
  or the clicks miss. Our patch (mod/engine/cnc-ddraw-qol.patch) adds:
    - fixchilds=5: keep scaling, send mouse input to the dialog control under the cursor (after
      robnadin/cnc-ddraw-ra2, MIT), and re-set YR's sliders once laid out so their thumbs aren't drawn
      at their DPI-scaled creation width;
    - WM_APP+151: write the game's frame buffer to Screenshots\yrqol-capture.bmp (yrbot screenshots);
    - WM_APP+153/154: record the frame buffer to Screenshots\yrqol-rec.raw (website video loops, tests/README).
  The source checkout lives in src/cnc-ddraw (gitignored); edit it there, then -ExportPatch.

  Needs the same Visual Studio 2022 Build Tools as scripts/build-phobos.ps1.

.EXAMPLE
  pwsh scripts/build-cnc-ddraw.ps1                 # clone if missing, apply the patch if not applied, build Release
  pwsh scripts/build-cnc-ddraw.ps1 -ExportPatch    # save the edits in src/cnc-ddraw into mod/engine/cnc-ddraw-qol.patch
#>
[CmdletBinding()]
param([switch]$ExportPatch)
$ErrorActionPreference = 'Stop'
# Build from a mapped drive letter, so this PC's folder names stay out of the binaries and Phobos.pdb.
. (Join-Path $PSScriptRoot 'neutral-drive.ps1')
if (-not $ExportPatch -and (Invoke-FromNeutralDrive $PSCommandPath $PSBoundParameters)) { return }
$Root     = Split-Path $PSScriptRoot -Parent
$Src      = Join-Path $Root 'src/cnc-ddraw'
$Patch    = Join-Path $Root 'mod/engine/cnc-ddraw-qol.patch'
$OutDir   = Join-Path $Root 'tools/bin/cnc-ddraw-qol'
$Manifest = Get-Content (Join-Path $Root 'tools/manifest.json') -Raw | ConvertFrom-Json
$Pin      = $Manifest.tools | Where-Object id -eq 'cnc-ddraw'
$Tag      = $Pin.tag
$Commit   = $Pin.sourceCommit

function Info($m) { Write-Host "==> $m" -ForegroundColor Cyan }
# The repo is on exFAT (no file ownership), so git needs safe.directory.
function G { git -c "safe.directory=*" -C $Src @args; if ($LASTEXITCODE) { throw "git $args failed" } }

if (-not (Test-Path (Join-Path $Src '.git'))) {
  Info "clone cnc-ddraw $Tag (shallow) -> src/cnc-ddraw"
  git -c "safe.directory=*" clone --depth 1 --branch $Tag "https://github.com/$($Pin.repo).git" $Src
  if ($LASTEXITCODE) { throw 'clone failed' }
}
$head = (G rev-parse HEAD).Trim()
if ($head -ne $Commit) { throw "src/cnc-ddraw is at $head, expected $Tag ($Commit). Re-clone it." }

if ($ExportPatch) {
  G add -A -N .
  $diff = G diff HEAD -- src inc
  New-Item -ItemType Directory -Force (Split-Path $Patch) | Out-Null
  [IO.File]::WriteAllText($Patch, (($diff -join "`n") + "`n"))
  Info "wrote $Patch ($((Get-Item $Patch).Length) bytes)"
  return
}

# A clean checkout gets the patch; an edited one (you've been working in src/cnc-ddraw) is built as it is.
git -c "safe.directory=*" -C $Src diff --quiet HEAD -- src inc
if ($LASTEXITCODE -eq 0) {
  G apply --whitespace=nowarn $Patch
  Info 'applied mod/engine/cnc-ddraw-qol.patch to the clean checkout'
} else {
  git -c "safe.directory=*" -C $Src apply --check --reverse $Patch 2>$null
  if ($LASTEXITCODE -eq 0) { Info 'patch already applied' }
  else { Write-Host '!!  src/cnc-ddraw has edits that are not in mod/engine/cnc-ddraw-qol.patch; building them anyway. Run -ExportPatch to save them.' -ForegroundColor Yellow }
  $global:LASTEXITCODE = 0
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'Visual Studio Build Tools not found (no vswhere.exe). See scripts/build-phobos.ps1 for the winget command.' }
$msbuild = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild with the C++ x86/x64 tools not found. Add the VCTools workload in the VS Installer.' }

# The solution names its platform "x86", so build the project directly (Release|Win32).
$null = Clear-BuiltElsewhere (Join-Path $Src 'bin/Release')
Info "build cnc-ddraw (Release|Win32) with $msbuild"
& $msbuild (Join-Path $Src 'cnc-ddraw.vcxproj') /m /nologo /v:minimal /p:Configuration=Release /p:Platform=Win32 "/p:SolutionDir=$Src\"
if ($LASTEXITCODE) { throw "MSBuild failed ($LASTEXITCODE)" }
Set-BuiltFrom (Join-Path $Src 'bin/Release')

New-Item -ItemType Directory -Force $OutDir | Out-Null
Copy-Item (Join-Path $Src 'bin/Release/ddraw.dll') $OutDir -Force
$hash = (Get-FileHash (Join-Path $OutDir 'ddraw.dll') -Algorithm SHA256).Hash
Info "built tools/bin/cnc-ddraw-qol/ddraw.dll (SHA-256 $hash). Run: pwsh scripts/setup.ps1 -Apply"
