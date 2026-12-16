<#
.SYNOPSIS
  Builds our Phobos (v0.5-alpha2 + the YR QoL patch) from source. setup.ps1 -Apply then installs it.

.DESCRIPTION
  The engine features (control-group bar, idle factories, extra hotkeys, Cycle Selection backport) are a
  patch on top of Phobos v0.5-alpha2: mod/engine/phobos-qol.patch. The source checkout lives in src/phobos
  (gitignored); you edit it there, then -ExportPatch writes your changes back into the patch file.

  Needs Visual Studio 2022 Build Tools with the C++ x86/x64 tools, a Windows SDK and ATL (asks for admin once):
    winget install --id Microsoft.VisualStudio.2022.BuildTools --exact --override "--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.Windows11SDK.26100 --add Microsoft.VisualStudio.Component.VC.ATL"
  (Phobos's .vsconfig names Windows10SDK.20348, but VS 17.14 accepts that ID without installing anything,
  which shows up as "Cannot open include file: 'stddef.h'". Any current Windows SDK works.)

.EXAMPLE
  pwsh scripts/build-phobos.ps1                 # clone if missing, apply the patch if not applied, build Release
  pwsh scripts/build-phobos.ps1 -ExportPatch    # save the edits in src/phobos into mod/engine/phobos-qol.patch
#>
[CmdletBinding()]
param(
  [switch]$ExportPatch,
  [string]$Configuration = 'Release'
)
$ErrorActionPreference = 'Stop'
# Build from a mapped drive letter, so this PC's folder names stay out of the binaries and Phobos.pdb.
. (Join-Path $PSScriptRoot 'neutral-drive.ps1')
if (-not $ExportPatch -and (Invoke-FromNeutralDrive $PSCommandPath $PSBoundParameters)) { return }
$Root     = Split-Path $PSScriptRoot -Parent
$Src      = Join-Path $Root 'src/phobos'
$Patch    = Join-Path $Root 'mod/engine/phobos-qol.patch'
$OutDir   = Join-Path $Root 'tools/bin/phobos-qol'
$Manifest = Get-Content (Join-Path $Root 'tools/manifest.json') -Raw | ConvertFrom-Json
$Pin      = $Manifest.tools | Where-Object id -eq 'phobos'
$Tag      = $Pin.tag
$Commit   = $Pin.sourceCommit

function Info($m) { Write-Host "==> $m" -ForegroundColor Cyan }
# src/phobos is on exFAT (no file ownership), so git needs safe.directory for it and its YRpp submodule.
function G { git -c "safe.directory=*" -C $Src @args; if ($LASTEXITCODE) { throw "git $args failed" } }

if (-not (Test-Path (Join-Path $Src '.git'))) {
  Info "clone Phobos $Tag (shallow, with YRpp) -> src/phobos"
  git -c "safe.directory=*" clone --depth 1 --branch $Tag --recurse-submodules --shallow-submodules "https://github.com/$($Pin.repo).git" $Src
  if ($LASTEXITCODE) { throw 'clone failed' }
}
$head = (G rev-parse HEAD).Trim()
if ($head -ne $Commit) { throw "src/phobos is at $head, expected $Tag ($Commit). Re-clone it." }

# The build's temp folder (.buildtmp, below) never belongs in the patch: a build that is running, or one that
# crashed, leaves compiler response files there, and -ExportPatch takes every new file it finds.
$gitExclude = Join-Path $Src '.git/info/exclude'
if (-not (Select-String -Quiet -SimpleMatch '.buildtmp/' $gitExclude)) { Add-Content $gitExclude '.buildtmp/' }
git -c "safe.directory=*" -C $Src rm -r -q --cached --ignore-unmatch .buildtmp 2>$null; $global:LASTEXITCODE = 0

if ($ExportPatch) {
  G add -A -N .                    # include new files in the diff without staging content
  # git's output is UTF-8: read it as such, or non-English letters in the sources come out garbled in the patch
  # (the console's code page decodes it, WriteAllText encodes again) and the clone no longer matches the patch.
  $oldEnc = [Console]::OutputEncoding
  [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
  try { $diff = G diff --binary HEAD -- . ':(exclude)YRpp' } finally { [Console]::OutputEncoding = $oldEnc }
  New-Item -ItemType Directory -Force (Split-Path $Patch) | Out-Null
  [IO.File]::WriteAllText($Patch, (($diff -join "`n") + "`n"))
  Info "wrote $Patch ($((Get-Item $Patch).Length) bytes)"
  # A new, moved or removed hook fails the full regression's hook map check until the map is updated: say so now
  # (~15 s; only a warning, the patch is written either way.).
  $mapCheck = Get-Item (Join-Path $PSScriptRoot '*-hookmap.py') | Where-Object Name -NotLike 'test-*' | Select-Object -First 1
  if ($mapCheck) {
    $said = & python -I $mapCheck.FullName --check 2>&1
    if ($LASTEXITCODE) { Write-Host ("!!  the hook map does not match the hooks in src/phobos:`n" + (($said | Select-Object -Last 8) -join "`n")) -ForegroundColor Yellow }
    $global:LASTEXITCODE = 0
  }
  return
}

# A clean checkout gets the patch; an edited one (you've been working in src/phobos) is built as it is.
G add -A -N .
git -c "safe.directory=*" -C $Src diff --quiet HEAD -- . ':(exclude)YRpp'
if ($LASTEXITCODE -eq 0) {
  G apply --whitespace=nowarn $Patch
  Info 'applied mod/engine/phobos-qol.patch to the clean checkout'
} else {
  git -c "safe.directory=*" -C $Src apply --check --reverse $Patch 2>$null
  if ($LASTEXITCODE -eq 0) { Info 'patch already applied' }
  else { Write-Host '!!  src/phobos has edits that are not in mod/engine/phobos-qol.patch; building them anyway. Run -ExportPatch to save them.' -ForegroundColor Yellow }
  $global:LASTEXITCODE = 0
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'Visual Studio Build Tools not found (no vswhere.exe). See Get-Help for the winget command.' }
$msbuild = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild with the C++ x86/x64 tools not found. Add the VCTools workload in the VS Installer.' }

# Mod version (mod/VERSION) for the main menu line and the multiplayer fingerprint (src/QoL/ModVersion.cpp).
# Version.g.h is listed in src/phobos/.git/info/exclude, so it never lands in the patch; rewritten only on change
# so an unchanged version doesn't force a rebuild.
$version = (Get-Content -Raw (Join-Path $Root 'mod/VERSION')).Trim()
if ($version -notmatch '^[0-9A-Za-z.\-]{1,8}$') { throw "mod/VERSION: '$version' is not a short version string (8 characters at most; 6 fit the main menu line best)" }
$exclude = Join-Path $Src '.git/info/exclude'
if (-not (Select-String -Quiet -SimpleMatch 'src/QoL/Version.g.h' $exclude)) { Add-Content $exclude 'src/QoL/Version.g.h' }
$versionHeader = Join-Path $Src 'src/QoL/Version.g.h'
$versionText = "#pragma once`r`n#define YRQOL_VERSION `"$version`"`r`n"
if (-not (Test-Path $versionHeader) -or (Get-Content -Raw $versionHeader) -ne $versionText) {
  [IO.File]::WriteAllText($versionHeader, $versionText)
}
Info "mod version $version"

# Chat filter word list: mod/engine/chatfilter-words.txt, scrambled into
# src/QoL/ChatFilterWords.g.h so it is built into Phobos.dll; excluded from the patch like Version.g.h.
if (-not (Select-String -Quiet -SimpleMatch 'src/QoL/ChatFilterWords.g.h' $exclude)) { Add-Content $exclude 'src/QoL/ChatFilterWords.g.h' }
& python -I (Join-Path $Root 'scripts/chatfilter-words.py') (Join-Path $Root 'mod/engine/chatfilter-words.txt') (Join-Path $Src 'src/QoL/ChatFilterWords.g.h')
if ($LASTEXITCODE) { throw "chatfilter-words.py failed ($LASTEXITCODE)" }

# Our menu texts in the game's languages: mod/lang/*.json into src/QoL/Lang.g.h and
# the crash window's dialogs in src/QoL/CrashDialog.g.rc; excluded from the patch like Version.g.h.
foreach ($g in 'src/QoL/Lang.g.h', 'src/QoL/CrashDialog.g.rc') {
  if (-not (Select-String -Quiet -SimpleMatch $g $exclude)) { Add-Content $exclude $g }
}
& python -I -X utf8 (Join-Path $Root 'scripts/menu-lang.py') header (Join-Path $Src 'src/QoL/Lang.g.h')
if ($LASTEXITCODE) { throw "menu-lang.py failed ($LASTEXITCODE)" }

# What this build is made from, noted next to the DLL: package-release.ps1 refuses one that isn't the release's.
$Sources = & python -I (Join-Path $PSScriptRoot 'built-from.py') before phobos
if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
Info "build Phobos ($Configuration, RELEASE build type) with $msbuild"
# The linker writes its temp folder's path into Phobos.pdb, which ships with every release: build with a temp
# folder inside the (gitignored) clone, so the Windows user's name never ends up in it.
$BuildTmp = Join-Path $Src '.buildtmp'
New-Item -ItemType Directory -Force $BuildTmp | Out-Null
$TmpWas = $env:TMP; $TempWas = $env:TEMP
try {
$env:TMP = $BuildTmp; $env:TEMP = $BuildTmp
$null = Clear-BuiltElsewhere (Join-Path $Src $Configuration)
# BuildType=RELEASE matches the official release build; PRERELEASE_SUFFIX stays "alpha2".
& $msbuild (Join-Path $Src 'Phobos.sln') /m /nodeReuse:false /nologo /v:minimal "/p:Configuration=$Configuration" /p:BuildType=RELEASE
if ($LASTEXITCODE) { throw "MSBuild failed ($LASTEXITCODE)" }
}
# Called with `&`, the script shares the session's environment: put it back, also after a failed build (ticket
# tool-build-phobos-leaves-temp-changed).
finally { $env:TMP = $TmpWas; $env:TEMP = $TempWas }
Set-BuiltFrom (Join-Path $Src $Configuration)

New-Item -ItemType Directory -Force $OutDir | Out-Null
foreach ($f in 'Phobos.dll', 'Phobos.pdb') { Copy-Item (Join-Path $Src "$Configuration/$f") $OutDir -Force }
Copy-Item (Join-Path $Src 'gamemd.edb') $OutDir -Force
& python -I (Join-Path $PSScriptRoot 'built-from.py') note phobos $Sources
if ($LASTEXITCODE) { throw "built-from.py failed ($LASTEXITCODE)" }
$hash = (Get-FileHash (Join-Path $OutDir 'Phobos.dll') -Algorithm SHA256).Hash
Info "built tools/bin/phobos-qol/Phobos.dll (SHA-256 $hash). Run: pwsh scripts/setup.ps1 -Apply"
