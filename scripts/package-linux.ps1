<#
.SYNOPSIS
  Builds the Linux test-PC package (PC-to-PC multiplayer tests under Wine) into tests/out/linux-pkg.
.DESCRIPTION
  battlelab-game.zip  the dev copy minus campaign movies, debug output, saves, screenshots, editor, manuals and the
                      ZeroTier identity (each install makes its own)
  movmd03.mix         required at start-up (kept out of the zip: it doesn't compress)
  battlelab-extra.zip mod/linux/play.sh + scripts/yrbot.py
  install.sh          mod/linux/install.sh ("sh install.sh wine" needs sudo; "sh install.sh game" unpacks)
  python embed        Windows Python for yrbot under Wine (tools/manifest.json sources: python-embed-win32)
  SHA256SUMS          checked by install.sh
  Serve it with: python -m http.server 8765 --bind <LAN IP>   (from tests/out/linux-pkg; stop it afterwards)
  On the Linux PC, set RA2MD.INI [Video] to the screen size, ddraw.ini [gamemd] renderer=opengl (old GPUs without
  Vulkan), and a different [MultiPlayer] Handle (hex character codes with a trailing comma: 4C,69,6E,75,78, = Linux).
#>
param([string]$DevDir = 'E:\Games\Battle Lab\Game')
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$out = Join-Path $repo 'tests\out\linux-pkg'
$stage = Join-Path $out 'stage'
New-Item -ItemType Directory -Force $stage | Out-Null
Remove-Item "$out\*.zip", "$out\SHA256SUMS" -ErrorAction SilentlyContinue

$lf = { param($src, $dst) [IO.File]::WriteAllText($dst, ((Get-Content $src -Raw) -replace "`r`n", "`n")) }
& $lf (Join-Path $repo 'mod\linux\play.sh') (Join-Path $stage 'play.sh')
& $lf (Join-Path $repo 'mod\linux\install.sh') (Join-Path $out 'install.sh')
Copy-Item (Join-Path $repo 'scripts\yrbot.py') $stage

$py = Join-Path $repo 'downloads\python-3.12.8-embed-win32.zip'
$pin = ((Get-Content (Join-Path $repo 'tools\manifest.json') -Raw | ConvertFrom-Json).sources | Where-Object id -eq 'python-embed-win32')
if (-not (Test-Path $py)) { throw "missing $py (download $($pin.url), sha256 $($pin.sha256))" }
if ((Get-FileHash $py).Hash -ne $pin.sha256) { throw "sha256 mismatch: $py" }
Copy-Item $py $out
Copy-Item (Join-Path $DevDir 'movmd03.mix') $out

Push-Location $DevDir
try {
  tar.exe -a -c -f "$out\battlelab-game.zip" --exclude 'movmd03.mix' --exclude 'MOVIES0*.MIX' --exclude 'debug' `
    --exclude 'Screenshots' --exclude 'Saved Games' --exclude 'zerotier' --exclude 'FinalAlert2' --exclude 'Manuals' `
    --exclude 'SYNC*.TXT' --exclude '*.log' *
  if ($LASTEXITCODE) { throw 'tar failed (game)' }
} finally { Pop-Location }
tar.exe -a -c -f "$out\battlelab-extra.zip" -C $stage play.sh yrbot.py
if ($LASTEXITCODE) { throw 'tar failed (extra)' }

$sums = Get-ChildItem $out -File | Where-Object Name -ne 'SHA256SUMS' | ForEach-Object { '{0}  {1}' -f (Get-FileHash $_.FullName).Hash.ToLower(), $_.Name }
[IO.File]::WriteAllText((Join-Path $out 'SHA256SUMS'), (($sums -join "`n") + "`n"))
Get-ChildItem $out -File | Select-Object Name, @{n = 'MB'; e = { [math]::Round($_.Length / 1MB, 1) } } | Format-Table -AutoSize
