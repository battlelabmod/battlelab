<#
.SYNOPSIS
  Builds a modded Yuri's Revenge dev copy from your Steam install. The Steam install is only ever read.

.EXAMPLE
  pwsh scripts/setup.ps1 -Fetch            # download pinned tools into downloads/ (records SHA-256 in tools/lock.json)
  pwsh scripts/setup.ps1 -Install          # copy game -> DevDir, install Phobos, apply mod/ overlay (incl. cnc-ddraw)
  pwsh scripts/setup.ps1 -Fetch -Install   # both
  pwsh scripts/setup.ps1 -Apply            # re-apply only the mod/ overlay (fast iteration on INI changes)
#>
[CmdletBinding()]
param(
  [string]$SteamDir = 'E:\Games\Steam\steamapps\common\Command & Conquer Red Alert II',
  [string]$DevDir   = 'C:\Games\Battle Lab\Game',
  [switch]$Fetch,
  [switch]$Install,
  [switch]$Apply,
  # Display layer. Default: our cnc-ddraw build from src/ddraw (scripts/build-cnc-ddraw.ps1): borderless or a window
  # (Alt+Enter), menus scaled with working clicks. -UseDDrawCompat goes back to the wrapper Steam ships
  # (borderless only, no window mode; yrbot can't take screenshots with it).
  [switch]$UseDDrawCompat,
  # Network layer. Default: our wsock32 (scripts/build-net.ps1; LAN like ipxemu, online play later).
  # -UseIpxemu goes back to the wsock32 Steam ships (ipxemu).
  [switch]$UseIpxemu,
  # Online play: -Apply adds one Windows Firewall rule allowing this install's
  # gamemd.exe in, behind one admin (UAC) confirmation, unless such a rule exists. -NoFirewall skips that (tests).
  [switch]$NoFirewall
)
$ErrorActionPreference = 'Stop'
$Root      = Split-Path $PSScriptRoot -Parent
$Manifest  = Get-Content (Join-Path $Root 'tools/manifest.json') -Raw | ConvertFrom-Json
$LockPath  = Join-Path $Root 'tools/lock.json'
$Downloads = Join-Path $Root 'downloads'
$ModDir    = Join-Path $Root 'mod'

# Always passed to the game by Play.cmd. Phobos pre-releases draw a red "please test the build before shipping"
# banner; its official switch hides it but must name the exact version in the banner ("v0.5.0.0-alpha2"), so
# update this when Phobos changes. A stale value is simply ignored and the banner comes back.
$GameSwitches = '-HideVersionWarning=0.5.0.0-alpha2'

function Info($m) { Write-Host "==> $m" -ForegroundColor Cyan }
function Warn($m) { Write-Host "!!  $m" -ForegroundColor Yellow }

# ---------------------------------------------------------------- exe check
function Test-GameExe([string]$exe) {
  # Steam/EA "Ultimate Collection" gamemd.exe is the 1.001 build (same link timestamp + entry point)
  # with larger resources. Phobos hooks by address, so code layout is what matters.
  $b  = [IO.File]::ReadAllBytes($exe)
  $pe = [BitConverter]::ToInt32($b, 0x3C)
  $ts = [BitConverter]::ToUInt32($b, $pe + 8)
  $ep = [BitConverter]::ToUInt32($b, $pe + 24 + 16) + 0x400000
  $ok = ($ts -eq 0x3BDF544E) -and ($ep -eq 0x7CD80F)
  if ($ok) { Info ("gamemd.exe looks like YR 1.001 code (timestamp 0x{0:X8}, entry 0x{1:X})" -f $ts, $ep) }
  else     { Warn ("gamemd.exe is NOT the 1.001 layout (timestamp 0x{0:X8}, entry 0x{1:X}); Phobos will likely crash" -f $ts, $ep) }
  return $ok
}

# ---------------------------------------------------------------- fetch
function Get-Lock { if (Test-Path $LockPath) { Get-Content $LockPath -Raw | ConvertFrom-Json -AsHashtable } else { @{} } }

# The SHA-256 of a download must be the one pinned in tools/lock.json; a new tool or version gets its pin here.
function Confirm-Pin($lock, [string]$key, [string]$file) {
  $hash = (Get-FileHash $file -Algorithm SHA256).Hash
  if ($lock.ContainsKey($key) -and $lock[$key] -ne $hash) { throw "SHA-256 mismatch for $key (lock $($lock[$key]), got $hash)" }
  $lock[$key] = $hash
}

function Invoke-Fetch {
  $lock = Get-Lock
  $hdr  = @{ 'User-Agent' = 'yr-mod-setup'; 'Accept' = 'application/vnd.github+json' }
  foreach ($t in $Manifest.tools) {
    $dir = Join-Path $Downloads "$($t.id)/$($t.tag)"
    New-Item -ItemType Directory -Force $dir | Out-Null
    if ($t.url) {
      # Non-GitHub source (single file), verified against the publisher's MD5 and our SHA-256 pin.
      $name = $t.assets[0]; $out = Join-Path $dir $name
      if (-not (Test-Path $out)) {
        Info "download $($t.id) $name"
        Invoke-WebRequest -Headers @{ 'User-Agent' = 'yr-mod-setup' } $t.url -OutFile $out
      }
      if ($t.md5 -and (Get-FileHash $out -Algorithm MD5).Hash -ne $t.md5) { throw "MD5 mismatch for $name" }
      Confirm-Pin $lock "$($t.id)@$($t.tag)/$name" $out
      continue
    }
    $rel = Invoke-RestMethod -Headers $hdr "https://api.github.com/repos/$($t.repo)/releases/tags/$($t.tag)"
    foreach ($name in $t.assets) {
      $asset = $rel.assets | Where-Object name -eq $name
      if (-not $asset) { throw "$($t.repo)@$($t.tag) has no asset '$name'" }
      $out = Join-Path $dir $name
      if (-not (Test-Path $out) -or (Get-Item $out).Length -ne $asset.size) {
        Info "download $($t.id) $name ($([math]::Round($asset.size/1MB,2)) MB)"
        Invoke-WebRequest -Headers @{ 'User-Agent' = 'yr-mod-setup' } $asset.browser_download_url -OutFile $out
      }
      Confirm-Pin $lock "$($t.id)@$($t.tag)/$name" $out
    }
  }
  # Sources with a fetchDir (the launcher's fonts): single files from a fixed URL into downloads/<fetchDir>,
  # checked against the SHA-256 pinned in the manifest itself.
  foreach ($s in ($Manifest.sources | Where-Object fetchDir)) {
    $dir = Join-Path $Downloads $s.fetchDir
    New-Item -ItemType Directory -Force $dir | Out-Null
    $files = if ($s.files) { $s.files } else { @([pscustomobject]@{ url = $s.url; sha256 = $s.sha256 }, [pscustomobject]@{ url = $s.licenseUrl; sha256 = $s.licenseSha256 }) }
    foreach ($f in ($files | Where-Object url)) {
      $name = Split-Path $f.url -Leaf; $out = Join-Path $dir $name
      if (-not (Test-Path $out)) { Info "download $($s.id) $name"; Invoke-WebRequest -Headers @{ 'User-Agent' = 'yr-mod-setup' } $f.url -OutFile $out }
      if ((Get-FileHash $out -Algorithm SHA256).Hash -ne $f.sha256) { throw "SHA-256 mismatch for downloads/$($s.fetchDir)/$name" }
    }
  }
  ($lock.GetEnumerator() | Sort-Object Key | ForEach-Object -Begin { $o = [ordered]@{} } -Process { $o[$_.Key] = $_.Value } -End { $o }) |
    ConvertTo-Json | Set-Content $LockPath -Encoding utf8
  Info "lock written: tools/lock.json"
}

function Get-ToolDir($id) {
  $t = $Manifest.tools | Where-Object id -eq $id
  $d = Join-Path $Downloads "$id/$($t.tag)"
  if (-not (Test-Path $d)) { throw "$id not downloaded yet - run with -Fetch" }
  return $d
}

# ---------------------------------------------------------------- ini merge
function Merge-Ini([string]$target, [string]$overlay, [switch]$AddOnly) {
  # Sets/adds every key from $overlay into $target, preserving everything else (order, comments).
  # -AddOnly: keys already in $target keep their value (player settings).
  $lines = [Collections.Generic.List[string]]::new()
  # Game INIs are ANSI (cp1252); read and write them as such so non-ASCII bytes survive.
  if (Test-Path $target) { $lines.AddRange([string[]]@(Get-Content $target -Encoding 1252)) }
  # Section headers may carry a trailing comment, e.g. "[JumpjetControls] ;gs ...". Missing that once made
  # [General] look like it ran into the next section, and keys got appended to the wrong section.
  $hdr = '^\s*\[([^\]]+)\]\s*(;.*)?$'
  $section = $null; $want = [ordered]@{}
  foreach ($l in Get-Content $overlay) {
    $s = $l.Trim()
    if ($s -eq '' -or $s.StartsWith(';')) { continue }
    if ($s -match $hdr) { $section = $Matches[1].Trim(); if (-not $want.Contains($section)) { $want[$section] = [ordered]@{} }; continue }
    if ($section -and $s -match '^([^=]+?)\s*=\s*(.*?)\s*(;.*)?$') { $want[$section][$Matches[1]] = $Matches[2] }
  }
  foreach ($sec in $want.Keys) {
    $start = -1
    for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i] -match $hdr -and $Matches[1].Trim() -ieq $sec) { $start = $i; break } }
    if ($start -lt 0) {
      if ($lines.Count -and $lines[$lines.Count-1].Trim() -ne '') { $lines.Add('') }
      $lines.Add("[$sec]"); foreach ($k in $want[$sec].Keys) { $lines.Add("$k=$($want[$sec][$k])") }
      continue
    }
    $end = $lines.Count
    for ($i = $start + 1; $i -lt $lines.Count; $i++) { if ($lines[$i] -match $hdr) { $end = $i; break } }
    foreach ($k in $want[$sec].Keys) {
      $hit = $false
      for ($i = $start + 1; $i -lt $end; $i++) {
        if ($lines[$i] -match "^\s*$([regex]::Escape($k))\s*=") { if (-not $AddOnly) { $lines[$i] = "$k=$($want[$sec][$k])" }; $hit = $true; break }
      }
      if (-not $hit) {
        # Insert after the section's last key: blank lines and comments just above the next header belong to
        # that next section (cnc-ddraw's ddraw.ini heads every game section with a "; Game name" comment).
        $at = $end; while ($at -gt $start + 1 -and ($lines[$at-1].Trim() -eq '' -or $lines[$at-1].TrimStart().StartsWith(';'))) { $at-- }
        $lines.Insert($at, "$k=$($want[$sec][$k])"); $end++
      }
    }
  }
  [IO.File]::WriteAllLines($target, $lines, [Text.Encoding]::GetEncoding(1252))
}

function Add-DefaultHotkeys([string]$target, [string]$defaults, [switch]$Quiet, [switch]$Override) {
  # Unlike Merge-Ini this never overwrites: a command keeps the player's own key, and a default is skipped
  # when its key is already taken by another command (the game would let only one of them fire).
  if (-not (Test-Path $target)) { Warn "no $(Split-Path $target -Leaf) yet (start the game once); default hotkeys not added"; return }
  $lines = [Collections.Generic.List[string]]::new()
  $lines.AddRange([string[]]@(Get-Content $target -Encoding 1252))
  $start = -1; for ($i = 0; $i -lt $lines.Count; $i++) { if ($lines[$i].Trim() -ieq '[Hotkey]') { $start = $i; break } }
  if ($start -lt 0) { Warn 'no [Hotkey] section in the keyboard file; default hotkeys not added'; return }
  $end = $lines.Count; for ($i = $start + 1; $i -lt $lines.Count; $i++) { if ($lines[$i] -match '^\s*\[') { $end = $i; break } }
  $bound = @{}; $used = @{}
  for ($i = $start + 1; $i -lt $end; $i++) {
    if ($lines[$i] -match '^\s*([^=;]+?)\s*=\s*(\d+)') { $bound[$Matches[1]] = $true; if ([int]$Matches[2]) { $used[[int]$Matches[2]] = $Matches[1] } }
  }
  $at = $end; while ($at -gt $start + 1 -and $lines[$at-1].Trim() -eq '') { $at-- }
  foreach ($l in Get-Content $defaults) {
    if ($l -notmatch '^\s*([^=;\[]+?)\s*=\s*(\d+)') { continue }
    $cmd = $Matches[1]; $code = [int]$Matches[2]
    if ($bound[$cmd]) { continue }
    if ($used[$code] -and $Override) {
      # The defaults file: the mod's key wins over the game's (its debug commands ForceWin / FreeMoney sit on Ctrl+W / Ctrl+M).
      $other = $used[$code]
      for ($i = $start + 1; $i -lt $at; $i++) { if ($lines[$i] -match "^\s*$([regex]::Escape($other))\s*=") { $lines[$i] = "$other=0"; break } }
      $used.Remove($code)
    }
    if ($used[$code]) { Warn "hotkey for '$cmd' not set: key $code is used by '$($used[$code])'"; continue }
    $lines.Insert($at++, "$cmd=$code"); $used[$code] = $cmd
    if (-not $Quiet) { Info "hotkey added: $cmd = $code" }
  }
  [IO.File]::WriteAllLines($target, $lines, [Text.Encoding]::GetEncoding(1252))
}

# ---------------------------------------------------------------- install
function Invoke-Install {
  if (-not (Test-Path (Join-Path $SteamDir 'gamemd.exe'))) { throw "No gamemd.exe in $SteamDir" }
  # Neither folder may hold the other (checked at the top for -Install and -Apply: steam-guard.ps1).
  Test-GameExe (Join-Path $SteamDir 'gamemd.exe') | Out-Null

  Info "copy game -> $DevDir (first run copies ~2 GB)"
  # An existing dev copy keeps its own settings and keys: Steam's copies would drop [Phobos] and make the run
  # below look like a first install, which resets the settings.
  $skip = @('steam_autocloud.vdf', 'DDrawCompat-*.log')
  foreach ($keep in 'RA2MD.INI', 'KeyboardMD.ini') {
    if (Test-Path (Join-Path $DevDir $keep)) { $skip += $keep; Info "keeping the dev copy's $keep" }
  }
  robocopy $SteamDir $DevDir /E /NFL /NDL /NJH /NJS /NP /XD SavesDir RMCache /XF @skip | Out-Null
  if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE)" }

  $ph = Get-ToolDir 'phobos'
  foreach ($f in ($Manifest.tools | Where-Object id -eq 'phobos').install) { Copy-Item (Join-Path $ph $f) $DevDir -Force }

  # No Ares since 0.3.0. Our own Phobos build (-Apply) replaces this upstream one.
  $sy  = Get-ToolDir 'syringe'
  $syx = Join-Path $sy 'extracted'
  Expand-Archive (Join-Path $sy 'Syringe-v0.1.0.4.zip') $syx -Force
  $exe = Get-ChildItem $syx -Recurse -Filter Syringe.exe | Select-Object -First 1
  if (-not $exe) { throw 'Syringe.exe not found in the SyringeEx zip (or antivirus removed it)' }
  Copy-Item $exe.FullName $DevDir -Force
  Info 'Phobos + SyringeEx v0.1.0.4 installed'

  # The display layer (cnc-ddraw or Steam's DDrawCompat) is set by Invoke-Apply, so -Apply alone can switch it.

  $wae = Join-Path $Downloads 'wae'
  if (Test-Path $wae) {
    $zip = Get-ChildItem $wae -Recurse -Filter *.zip | Select-Object -First 1
    Expand-Archive $zip.FullName (Join-Path $Root 'tools/bin/wae') -Force
    Info 'World-Altering Editor extracted to tools/bin/wae'
  }

  Invoke-Apply
}

function Set-DisplayLayer {
  if ($UseDDrawCompat) {
    foreach ($f in 'ddraw.ini', 'cnc-ddraw config.exe', 'ddraw.cnc-ddraw.dll') { Remove-Item (Join-Path $DevDir $f) -Force -ErrorAction SilentlyContinue }
    Remove-Item (Join-Path $DevDir 'Shaders') -Recurse -Force -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $SteamDir 'ddraw.dll'), (Join-Path $SteamDir 'DDrawCompat.ini') $DevDir -Force
    Info 'display: Steam DDrawCompat (borderless only)'
    return
  }
  # Our display layer, all from our own build (scripts/build-cnc-ddraw.ps1; nothing is downloaded since 0.3.0):
  # ddraw.dll, and once the default ddraw.ini it writes from src/ddraw/src/config.c
  # (ddraw.ini keeps the player's own changes and saved window position after that). No shaders (our ddraw.ini uses
  # the built-in "Sharp bilinear") and no config tool: an earlier copy's "cnc-ddraw config.exe" goes, as in the install
  # step (install_apply.py OLD_GAME_FILES).
  $qolDir = Join-Path $Root 'tools/bin/cnc-ddraw-qol'
  if (-not (Test-Path (Join-Path $qolDir 'ddraw.dll')) -or -not (Test-Path (Join-Path $qolDir 'ddraw.ini'))) {
    Warn 'no tools/bin/cnc-ddraw-qol/ddraw.dll or ddraw.ini: the dev copy keeps its display layer. Run scripts/build-cnc-ddraw.ps1'
    return
  }
  if (-not (Test-Path (Join-Path $DevDir 'ddraw.ini'))) {
    Copy-Item (Join-Path $qolDir 'ddraw.ini') $DevDir
    Info 'display layer settings: default ddraw.ini from our build (replaces Steam DDrawCompat in the dev copy only)'
  }
  Copy-Item (Join-Path $qolDir 'ddraw.dll') $DevDir -Force
  Info 'installed our cnc-ddraw build (tools/bin/cnc-ddraw-qol)'
  Remove-Item (Join-Path $DevDir 'cnc-ddraw config.exe') -Force -ErrorAction SilentlyContinue
  Merge-Ini (Join-Path $DevDir 'ddraw.ini') (Join-Path $ModDir 'overlays/ddraw.ini')
}

function Invoke-Apply {
  if (-not (Test-Path $DevDir)) { throw "$DevDir missing - run with -Install first" }
  # (yrqol-launcher-*: the launcher check's stand-in, see game-guard.ps1)
  if (Get-Process gamemd -ErrorAction SilentlyContinue | Where-Object Path -NotMatch '\\yrqol-launcher-') { throw 'the game is running (it locks Phobos.dll and ddraw.dll); close it first' }
  # 0. launcher. Play.cmd starts gamemd.exe itself: our ddraw.dll places the engine
  # DLLs' hooks at the game's entry (src/ddraw/src/hookplace.c), taking the DLLs from BATTLELAB_HOOK_DLLS.
  # Full path to the game: cmd may be configured not to search the current folder (NoDefaultCurrentDirectoryInExePath).
  # cmd waits for the game, so the launcher's watch on Play.cmd still sees the game end.
  # $GameSwitches (e.g. Phobos's -HideVersionWarning) go in front of whatever the caller passes.
  # The DLL list is in a fixed order: it decides which DLL's hook runs first where two hook one address, and so the
  # layout of a save.
  # Play-classic.cmd (dev copy only; players have no Syringe.exe since 0.3.0): the old
  # launch through Syringe.exe with the same DLLs in the same order, for the hook parity check and run-tests -Syringe.
  # -i= list; --detach: Syringe lets go of the game once the hooks are placed and still waits for it. install_apply.py
  # and mod/linux/play.sh write the same Play.cmd launch.
  # Since 0.3.0 neither launch loads Ares.dll. The dev copy drops what earlier setups put there for it, as an update does
  # for players (install_apply.py OLD_GAME_FILES), plus the launch files the old run-tests -Ares / -NoAres wrote.
  foreach ($old in 'Ares.dll', 'Ares.dll.inj', 'ares.mix', 'license_ares.txt', 'Play-ares.cmd', 'Play-classic-ares.cmd', 'Play-noares.cmd', 'Play-classic-noares.cmd') {
    $p = Join-Path $DevDir $old
    if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force; Info "removed $old (no Ares since 0.3.0)" }
  }
  # Key presets' folder, as install_apply.py makes it (PRESETS_DIR)
  New-Item -ItemType Directory -Force (Join-Path $DevDir 'Keyboard Presets') | Out-Null
  # The WINEDLLOVERRIDES line: under Wine our ddraw.dll and wsock32.dll must win over Wine's builtins (Windows ignores
  # it); the same line as install_apply.py PLAY_WINE.
  Set-Content (Join-Path $DevDir 'Play.cmd') "@echo off`r`ncd /d `"%~dp0`"`r`nset `"WINEDLLOVERRIDES=ddraw,wsock32=n,b;%WINEDLLOVERRIDES%`"`r`nset BATTLELAB_HOOK_DLLS=CnCNet-Spawner.dll,Phobos.dll`r`n`"%~dp0gamemd.exe`" $GameSwitches %*`r`n" -Encoding ascii
  Set-Content (Join-Path $DevDir 'Play-classic.cmd') "@echo off`r`ncd /d `"%~dp0`"`r`n`"%~dp0Syringe.exe`" `"gamemd.exe`" -i=CnCNet-Spawner.dll -i=Phobos.dll --detach --args=`"$GameSwitches %*`"`r`n" -Encoding ascii
  # 0a. "Battle Lab.exe" (scripts/build-launcher.ps1): starts Play.cmd with no console window and shows our loading card until the game's window is up
  $launcher = Join-Path $Root 'tools/bin/launcher/Battle Lab.exe'
  if (Test-Path $launcher) {
    $old = Join-Path $DevDir 'Battle Lab.exe'
    $changed = -not (Test-Path $old) -or (Get-FileHash $old).Hash -ne (Get-FileHash $launcher).Hash
    # An open launcher locks its exe: copy only when it changed, and if it is locked, skip just this file with a
    # warning instead of stopping halfway with the rest (Phobos, INIs) not installed.
    if (-not $changed) { Info 'Battle Lab.exe (launcher) already up to date' }
    else {
      try { Copy-Item $launcher $DevDir -Force -ErrorAction Stop; Info 'installed Battle Lab.exe (launcher)' }
      catch { Warn "Battle Lab.exe not updated: it is open (close the launcher and run -Apply again). Everything else goes on. ($($_.Exception.Message))"; $changed = $false }
    }
    # Explorer caches icons by path: after a new Battlelab icon, shortcuts to this exe kept the old one until refreshed.
    $ie4 = Join-Path $env:SystemRoot 'System32\ie4uinit.exe'
    if ($changed -and (Test-Path $ie4)) { & $ie4 -show; Info 'refreshed the Windows icon cache' }
  }
  else { Warn 'no tools/bin/launcher/Battle Lab.exe: only Play.cmd (with its console window). Run scripts/build-launcher.ps1' }
  # 1. loose files copied as-is
  $loose = Join-Path $ModDir 'files'
  if (Test-Path $loose) { Copy-Item (Join-Path $loose '*') $DevDir -Recurse -Force }
  # 1-. the copy's gamemd.exe stays exactly the game's own: its icon and name everywhere (taskbar, Task Manager,
  # Explorer, the firewall prompt, 2026-11-28 policy). A copy an older -Apply re-branded
  # (exe_brand.py, retired) gets the original back from the Steam install (only read), and Battlelab.ico is no
  # longer put next to the game.
  $devExe, $steamExe = (Join-Path $DevDir 'gamemd.exe'), (Join-Path $SteamDir 'gamemd.exe')
  if ((Test-Path $steamExe) -and (Get-FileHash $devExe).Hash -ne (Get-FileHash $steamExe).Hash) {
    Copy-Item $steamExe $devExe -Force; Info "gamemd.exe: the game's own again (original icon and name)"
  }
  $oldIco = Join-Path $DevDir 'Battlelab.ico'
  if (Test-Path $oldIco) { Remove-Item $oldIco -Force }
  # 1a. our Phobos build (alpha2 + mod/engine/phobos-qol.patch, from scripts/build-phobos.ps1) replaces the release DLL
  $qol = Join-Path $Root 'tools/bin/phobos-qol'
  if (Test-Path (Join-Path $qol 'Phobos.dll')) {
    foreach ($f in 'Phobos.dll', 'Phobos.pdb', 'gamemd.edb') { Copy-Item (Join-Path $qol $f) $DevDir -Force }
    Info 'installed our Phobos build (tools/bin/phobos-qol)'
  } else {
    Warn 'no tools/bin/phobos-qol/Phobos.dll: engine features (control-group bar, idle factories, extra hotkeys) are off. Run scripts/build-phobos.ps1'
  }
  # 1a2. network layer: our wsock32 (mod/engine/net, docs/MULTIPLAYER-ONLINE.md) replaces Steam's ipxemu
  $net = Join-Path $Root 'tools/bin/net-qol/wsock32.dll'
  if ($UseIpxemu -or -not (Test-Path $net)) {
    Copy-Item (Join-Path $SteamDir 'wsock32.dll') $DevDir -Force
    if (-not $UseIpxemu) { Warn 'no tools/bin/net-qol/wsock32.dll: using Steam ipxemu for LAN. Run scripts/build-net.ps1' }
    else { Info 'network: Steam ipxemu' }
  } else {
    Copy-Item $net $DevDir -Force
    Info 'installed our network layer (tools/bin/net-qol)'
  }
  # 1a3. firewall: Windows asks once per program the first time it opens a port, and that prompt steals the screen
  # from the game. So, like Steam for the original game, allow this install's gamemd.exe in once, behind one admin
  # confirmation. Read-only check first: nothing happens when an enabled inbound allow rule for it exists already.
  # Declined or failed: the game still connects out (possibly relayed), and Windows' own prompt is the fallback.
  if (-not $UseIpxemu -and -not $NoFirewall) {
    $exe = Join-Path $DevDir 'gamemd.exe'
    $allowed = @(Get-NetFirewallApplicationFilter -Program $exe -ErrorAction SilentlyContinue |
      Get-NetFirewallRule -ErrorAction SilentlyContinue |
      Where-Object { "$($_.Enabled)" -eq 'True' -and "$($_.Direction)" -eq 'Inbound' -and "$($_.Action)" -eq 'Allow' })
    if ($allowed.Count) { Info 'firewall: gamemd.exe is already allowed for online play' }
    else {
      Info 'firewall: Windows will ask once (admin) to allow Battle Lab for online play with friends'
      $rule = "New-NetFirewallRule -DisplayName 'Battle Lab: Yuri''s Revenge' -Description 'Online play with friends (Battle Lab network layer)' -Direction Inbound -Action Allow -Profile Private,Public -Program '$($exe.Replace("'", "''"))' | Out-Null"
      $enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($rule))
      try {
        $p = Start-Process powershell -Verb RunAs -WindowStyle Hidden -Wait -PassThru -ArgumentList '-NoProfile', '-EncodedCommand', $enc
        if ($p.ExitCode) { Warn "firewall: the rule wasn't added (exit $($p.ExitCode)); Windows will ask the first time you play online" }
        else { Info 'firewall: gamemd.exe allowed for online play' }
      } catch { Warn "firewall: not added (admin confirmation declined); Windows will ask the first time you play online" }
    }
  }
  # 1b. our own generated art (sidebar tab progress bars), loose in the game folder
  python -I (Join-Path $PSScriptRoot 'makeart.py') --out $DevDir --game $SteamDir
  if ($LASTEXITCODE) { throw 'makeart.py failed' }
  # An earlier version wrote the large pips over pips2.shp itself; that loose file would hide the original from
  # the "Large unit pips" toggle (the game has no loose pips2.shp of its own).
  $oldPips = Join-Path $DevDir 'pips2.shp'
  if ((Test-Path $oldPips) -and -not (Test-Path (Join-Path $SteamDir 'pips2.shp'))) { Remove-Item $oldPips }
  # 2. INI overlays merged into the game's (or extracted base) INIs
  if (-not (Test-Path (Join-Path $ModDir 'base/rulesmd.ini'))) {
    Info 'extracting vanilla INIs from the Steam MIX files -> mod/base'
    python -I (Join-Path $PSScriptRoot 'mix.py') extract-base --game $SteamDir --out (Join-Path $ModDir 'base')
    if ($LASTEXITCODE) { throw 'mix.py extract-base failed' }
  }
  # RA2MD.INI holds the player's settings, now also changed in game (QoL Settings). The first install sets our
  # defaults; later ones only add keys that are missing, so in-game choices survive setup -Apply.
  $ra2md = Join-Path $DevDir 'RA2MD.INI'
  $firstInstall = -not ((Test-Path $ra2md) -and (Select-String -Path $ra2md -Pattern '^\s*\[Phobos\]' -Quiet))
  Merge-Ini $ra2md (Join-Path $ModDir 'overlays/RA2MD.ini') -AddOnly:(-not $firstInstall)
  if ($firstInstall) {
    # Pick the resolution for this monitor (overlay's 1920x1080 is the fallback): see pick-resolution.ps1.
    . (Join-Path $PSScriptRoot 'pick-resolution.ps1')
    $mon = Get-MonitorSize
    if ($mon) {
      $res = Select-GameResolution $mon.Width $mon.Height
      Info ("monitor {0}x{1} @ {2} Hz -> game resolution {3}x{4}" -f $mon.Width, $mon.Height, $mon.Hz, $res.Width, $res.Height)
      $tmp = New-TemporaryFile
      Set-Content $tmp "[Video]`r`nScreenWidth=$($res.Width)`r`nScreenHeight=$($res.Height)"
      Merge-Ini $ra2md $tmp
      Remove-Item $tmp
    }
  }
  # Restore Defaults on the QoL Settings page reads the [Phobos] defaults from this copy of the overlay, so the page
  # and a fresh install can't disagree (SettingsMenu.cpp).
  Copy-Item (Join-Path $ModDir 'overlays/RA2MD.ini') (Join-Path $DevDir 'QoLDefaults.ini') -Force
  Add-DefaultHotkeys (Join-Path $DevDir 'KeyboardMD.ini') (Join-Path $ModDir 'overlays/KeyboardMD.ini')
  # Restore Defaults on the Keyboard page (src/QoL/KeyboardMenu.cpp): the game's own keys (KEYBOARDMD.INI from
  # langmd.mix, never a loose copy) plus the mod's default keys.
  $kbDefaults = Join-Path $DevDir 'KeyboardQoLDefaults.ini'
  python -I (Join-Path $PSScriptRoot 'mix.py') extract (Join-Path $SteamDir 'langmd.mix/keyboardmd.ini') $kbDefaults | Out-Null
  if ($LASTEXITCODE) { Warn 'could not extract keyboardmd.ini from langmd.mix; Restore Defaults on the Keyboard page will not work'; $global:LASTEXITCODE = 0 }
  else { Add-DefaultHotkeys $kbDefaults (Join-Path $ModDir 'overlays/KeyboardMD.ini') -Quiet -Override }
  Set-DisplayLayer
  foreach ($name in 'rulesmd.ini', 'artmd.ini', 'aimd.ini', 'thememd.ini') {
    $overlay = Join-Path $ModDir "overlays/$name"
    $base    = Join-Path $ModDir "base/$name"
    if (-not (Test-Path $overlay)) { continue }
    if (-not (Test-Path $base)) { Warn "skip $name - put the vanilla file in mod/base/ (extract from the game MIX files)"; continue }
    Copy-Item $base (Join-Path $DevDir $name) -Force
    Merge-Ini (Join-Path $DevDir $name) $overlay
  }
  Info "mod overlay applied. Launch: `"$DevDir\Battle Lab.exe`" (or Play.cmd)"
}

if (-not ($Fetch -or $Install -or $Apply)) { Get-Help $MyInvocation.MyCommand.Path -Examples; return }
if ($Fetch)   { Invoke-Fetch }
# The Steam install is read-only: -Install and -Apply both refuse a DevDir that is it, holds it or sits in it
# (a copy onto itself also cuts the files to 0 bytes).
. (Join-Path $PSScriptRoot 'steam-guard.ps1')
if ($Install -or $Apply) { Assert-SeparateFromSteam $SteamDir $DevDir }
if ($Install) { Invoke-Install } elseif ($Apply) { Invoke-Apply }
