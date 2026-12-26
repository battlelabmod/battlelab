<#
.SYNOPSIS
  Starts the modded game straight into a skirmish via the CnCNet spawner (skips all menus).
.EXAMPLE
  pwsh scripts/skirmish.ps1                       # mod/spawn/skirmish.ini
  pwsh scripts/skirmish.ps1 -Spawn mod/spawn/other.ini
  pwsh scripts/skirmish.ps1 -NoSpawn -GameArgs '-LOG'   # no SPAWN.INI: the game starts at the main menu
#>
param(
  [string]$DevDir   = 'C:\Games\Battle Lab\Game',
  [string]$SteamDir = 'E:\Games\Steam\steamapps\common\Command & Conquer Red Alert II',
  [string]$Spawn    = (Join-Path (Split-Path $PSScriptRoot -Parent) 'mod/spawn/skirmish.ini'),
  [string]$GameArgs = '-SPAWN',   # add -LOG for the Phobos debug log in <game>\debug\
  [switch]$NoSpawn,               # main menu instead of a skirmish: skips the map and SPAWN.INI (leave -SPAWN out)
  [string]$PlayCmd  = 'Play.cmd'  # run-tests -Syringe passes Play-classic.cmd
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'steam-guard.ps1')
Assert-SeparateFromSteam $SteamDir $DevDir   # never copy into the read-only Steam install

# Spawner DLL (loaded alongside Phobos)
$sp = Join-Path $Root 'downloads/spawner/v0.0.0.17'
$spx = Join-Path $sp 'extracted'
if (-not (Test-Path (Join-Path $spx 'CnCNet-Spawner.dll'))) { Expand-Archive (Join-Path $sp 'CnCNet-Spawner-v0.0.0.17.zip') $spx -Force }
# The game before this one, or a virus scan, may still hold the old one for a moment.
. (Join-Path $PSScriptRoot 'copy-held.ps1')
foreach ($f in 'CnCNet-Spawner.dll', 'CnCNet-Spawner.pdb') { Copy-WhenFree (Join-Path $spx $f) $DevDir }

if ($NoSpawn) {
  if ($GameArgs -match '(^|\s)-SPAWN(\s|$)') { throw '-NoSpawn: leave -SPAWN out of -GameArgs' }
  Start-Process cmd.exe -ArgumentList '/c', "`"$DevDir\$PlayCmd`" $GameArgs" -WorkingDirectory $DevDir -WindowStyle Hidden
  Write-Host '==> launching to the main menu'
  return
}

# The map named in Scenario= must be a loose file; pull it out of the YR map package if needed.
$map = (Select-String -Path $Spawn -Pattern '^\s*Scenario\s*=\s*(.+?)\s*$').Matches[0].Groups[1].Value
# A campaign mission (IsSinglePlayer=yes, e.g. mod/spawn/campaign.ini) is read from the game's own MIX files.
$campaign = [bool](Select-String -Path $Spawn -Pattern '^\s*IsSinglePlayer\s*=\s*(yes|true|1)\s*$')
if (-not $campaign -and -not (Test-Path (Join-Path $DevDir $map))) {
  $pkg = Get-ChildItem $SteamDir -File | Where-Object { $_.Extension -in '.yro', '.mmx' } |
    Where-Object { (python -I (Join-Path $PSScriptRoot 'mix.py') list $_.FullName) -match ('{0:X8}' -f [uint32](python -I -c "import sys; sys.path.insert(0, sys.argv[1]); import mix; print(mix.mix_id(sys.argv[2]))" $PSScriptRoot $map)) } |
    Select-Object -First 1
  if (-not $pkg) { throw "map $map not found in any .yro/.mmx package" }
  python -I (Join-Path $PSScriptRoot 'mix.py') extract "$($pkg.FullName)/$map" (Join-Path $DevDir $map)
}

Copy-Item $Spawn (Join-Path $DevDir 'SPAWN.INI') -Force
# Hidden console: a visible cmd window steals focus from the game right after launch.
Start-Process cmd.exe -ArgumentList '/c', "`"$DevDir\$PlayCmd`" $GameArgs" -WorkingDirectory $DevDir -WindowStyle Hidden
Write-Host "==> skirmish launching: $map"
