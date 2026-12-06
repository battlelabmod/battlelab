<#
.SYNOPSIS
  Builds the player installer: dist/BattleLab-Setup.exe + its .sha256 (board 6rm29s6y11kkdiz6ecph).
.DESCRIPTION
  The installer (mod/installer/installer.c, scripts/build-installer.ps1) with a zip appended: only Battle Lab's own
  files and the third-party tools it runs on (Phobos build, Ares, Syringe, cnc-ddraw build, network layer, launcher),
  our INI overlays and loose files, the install step (scripts/install_apply.py + mix.py + makeart.py) and the pinned
  Windows Python that runs it (tools/manifest.json sources: python-embed-win32). No game file, no test, no doc, no
  test driver (yrbot), no logs or identities: the player's own Yuri's Revenge supplies the game (copied by the
  installer), and the game INIs / art are built from the player's MIX files at install time.
  Licences: mod/files/Battle Lab third-party licenses.txt covers every shipped component; the source address the
  GPL needs comes from tools/manifest.json release.sourceUrl (warns while it is empty).
  Build first: build-phobos.ps1, build-net.ps1, build-cnc-ddraw.ps1, build-launcher.ps1, setup.ps1 -Fetch.

  Signing (board sec-update-signing): BattleLab-Setup.exe.sig is an ECDSA P-256 signature (64 bytes r||s) made
  with the non-exportable CNG key "BattleLabRelease" in this user's key store (scripts/release-key.ps1) over the
  SHA-256 of "BattleLab-Setup.exe\n<mod/VERSION>\n<the setup's SHA-256, lowercase hex>\n". The launcher refuses an
  update without it, so the GitHub release must be tagged v<mod/VERSION> and carry all three files. Fails if the
  key is missing or isn't the one in mod/launcher/release-pubkey.h, and checks its own signature with that file.
  Nothing is uploaded or published.
  The launcher and the setup stub are taken from tools/bin as last built, so both must have been built for mod/VERSION
  (board bug-release-stale-launcher-version): a launcher left at the old version would say the old version after
  updating and offer the same update forever. Their FileVersion is compared with mod/VERSION first; a mismatch stops.
.PARAMETER OutDir
  Where the setup, its .sha256 and .sig go (default dist/).
.PARAMETER CheckVersionsOnly
  Only the version check above (no key, nothing written): exit 0 and a `VERSIONS ok` line, or a stop naming the exe.
.PARAMETER ExpectVersion
  With -CheckVersionsOnly: the version to compare with instead of mod/VERSION (for the check's own test).
#>
#Requires -Version 7  # PowerShell 7 (pwsh): Windows PowerShell 5.1 lacks the .NET calls these use
param([string]$OutDir, [switch]$CheckVersionsOnly, [string]$ExpectVersion)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Manifest = Get-Content (Join-Path $Root 'tools/manifest.json') -Raw | ConvertFrom-Json
$version = (Get-Content -Raw (Join-Path $Root 'mod/VERSION')).Trim()
if ($ExpectVersion) {
  if (-not $CheckVersionsOnly) { throw '-ExpectVersion is only for -CheckVersionsOnly: a release is always mod/VERSION' }
  $version = $ExpectVersion
}
$Dist = if ($OutDir) { [IO.Path]::GetFullPath($OutDir) } else { Join-Path $Root 'dist' }

# The launcher and setup stub must be this version's builds (their FileVersion string is mod/VERSION at build time).
foreach ($e in @(@('tools/bin/launcher/Battle Lab.exe', 'build-launcher.ps1'), @('tools/bin/installer/Battle Lab Setup.exe', 'build-installer.ps1'))) {
  $exe = Join-Path $Root $e[0]
  if (-not (Test-Path $exe)) { throw "missing $($e[0]): run $($e[1]) first" }
  $fv = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe).FileVersion
  $fv = if ($fv) { $fv.Trim() } else { '' }
  if ($fv -ne $version) { throw "$($e[0]) was built for version '$fv', not '$version' (mod/VERSION): run $($e[1]) again before packaging" }
}
if ($CheckVersionsOnly) { Write-Host "VERSIONS ok: launcher and setup are both $version"; exit 0 }

# The release key first, before minutes of packing: it must be here and be the key the launcher has built in.
$KeyName = 'BattleLabRelease'
$Ksp = [System.Security.Cryptography.CngProvider]::MicrosoftSoftwareKeyStorageProvider
$UserKey = [System.Security.Cryptography.CngKeyOpenOptions]::UserKey
if ($version -notmatch '^[0-9][0-9A-Za-z.-]{0,30}$') { throw "mod/VERSION '$version' can't be a release tag the launcher takes (digits first, letters, digits, . and - only)" }
$pubFile = Join-Path $Root 'mod/launcher/release-pubkey.h'
if (-not (Test-Path $pubFile)) { throw "missing $pubFile (scripts/release-key.ps1 writes it from the release key)" }
$pub = [byte[]]@([regex]::Matches((Get-Content -Raw $pubFile).Split('{')[1].Split('}')[0], '0x([0-9a-fA-F]{2})') | ForEach-Object { [Convert]::ToByte($_.Groups[1].Value, 16) })
if ($pub.Length -ne 72 -or [BitConverter]::ToUInt32($pub, 0) -ne 0x31534345 -or [BitConverter]::ToUInt32($pub, 4) -ne 32) { throw "$pubFile doesn't hold a 72-byte ECDSA P-256 public blob" }
if (-not [System.Security.Cryptography.CngKey]::Exists($KeyName, $Ksp, $UserKey)) {
  throw "the release signing key '$KeyName' is not in this Windows user's key store, so this release can't be signed and no launcher would install it. Sign on the PC that has it (scripts/release-key.ps1 -Check); if it is lost, see docs/ENGINE-NOTES.md 'Launcher' (Release signing)."
}
$k = [System.Security.Cryptography.CngKey]::Open($KeyName, $Ksp, $UserKey)
try { $have = $k.Export([System.Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob) } finally { $k.Dispose() }
if ([Convert]::ToHexString($have) -ne [Convert]::ToHexString($pub)) { throw "the key '$KeyName' on this PC is not the one in mod/launcher/release-pubkey.h: launchers would refuse what it signs" }
# the launcher going into the payload must be a release build, with this key built in (not a test build's key)
$lHex = [Convert]::ToHexString([IO.File]::ReadAllBytes((Join-Path $Root 'tools/bin/launcher/Battle Lab.exe')))
$pHex = [Convert]::ToHexString($pub)
$at = $lHex.IndexOf($pHex, [StringComparison]::Ordinal)
while ($at -ge 0 -and $at % 2) { $at = $lHex.IndexOf($pHex, $at + 1, [StringComparison]::Ordinal) }
if ($at -lt 0) { throw "tools/bin/launcher/Battle Lab.exe doesn't have the release key built in: run build-launcher.ps1 (no -TestPubKey)" }
# A key without a password signs for anyone who can run a program as this user (ticket o1si1ijo7pm2v075kcul).
$k = [System.Security.Cryptography.CngKey]::Open($KeyName, $Ksp, $UserKey)
try { $pol = $k.UIPolicy } finally { $k.Dispose() }
if (-not ($pol -and ($pol.ProtectionLevel -band [System.Security.Cryptography.CngUIProtectionLevels]::ForceHighProtection))) {
  throw "the release key '$KeyName' has no password, so it is not used: product makes a new one with scripts/release-key.ps1 -Replace -Protect (docs/ENGINE-NOTES.md 'Release signing')"
}

# Sign only the reviewed release commit (security review 2026-12-05, ticket o1si1ijo7pm2v075kcul): main, tagged
# v<mod/VERSION>, nothing changed in tracked files. Then show what changed on the update path since the last release,
# so the password is typed knowing what it signs.
function Invoke-Git { $o = & git -c "safe.directory=$($Root -replace '\\','/')" -C $Root @args 2>$null; if ($LASTEXITCODE) { return $null }; $o }
$branch = Invoke-Git rev-parse --abbrev-ref HEAD
if ($branch -ne 'main') { throw "a release is signed from main (now on '$branch'): docs/VERSIONING.md 'At a release'" }
if (Invoke-Git status --porcelain --untracked-files=no) { throw 'tracked files have changes that are not committed: a release is signed only from the committed release commit' }
if (@(Invoke-Git tag --points-at HEAD) -notcontains "v$version") { throw "HEAD is not tagged v${version}: tag the release commit first (docs/VERSIONING.md step 1)" }
$prev = Invoke-Git describe --tags --abbrev=0 'HEAD^'
Write-Host ''
Write-Host "==> signing release v$version, commit $(Invoke-Git log -1 --format='%h %s')"
if ($prev) {
  $watch = @('mod/launcher', 'mod/installer', 'scripts/package-release.ps1', 'scripts/release-key.ps1', 'scripts/install_apply.py', 'tools/manifest.json')
  $stat = Invoke-Git diff --stat "$prev..HEAD" -- @watch
  if ($stat) { Write-Host "    the update path changed since ${prev}:"; $stat | ForEach-Object { Write-Host "      $_" } }
  else { Write-Host "    the update path (launcher, setup, signing, install step) is unchanged since $prev" }
} else { Write-Host '    no earlier release tag: this is the first release' }
Write-Host '    Type the key password only if this is the release you meant to make.'
Write-Host ''
$Stage = Join-Path $Dist 'stage'
$Pay = Join-Path $Stage 'payload'
Remove-Item $Stage -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Join-Path $Pay 'bin'), (Join-Path $Pay 'scripts'), (Join-Path $Pay 'mod'), (Join-Path $Pay 'python') | Out-Null
function Need($p) { if (-not (Test-Path $p)) { throw "missing $p (build or fetch it first)" }; $p }
function Tool($id) { $t = $Manifest.tools | Where-Object id -eq $id; Need (Join-Path $Root "downloads/$id/$($t.tag)") }

$bin = Join-Path $Pay 'bin'
# cnc-ddraw release (ddraw.ini, shaders, config tool) first; our ddraw.dll replaces its DLL.
Expand-Archive (Need (Join-Path (Tool 'cnc-ddraw') 'cnc-ddraw.zip')) $bin -Force
Copy-Item (Need (Join-Path $Root 'tools/bin/cnc-ddraw-qol/ddraw.dll')) $bin -Force
foreach ($f in 'Phobos.dll', 'Phobos.pdb', 'gamemd.edb') { Copy-Item (Need (Join-Path $Root "tools/bin/phobos-qol/$f")) $bin }
$ares = Join-Path (Tool 'ares') 'extracted'
foreach ($f in 'Ares.dll', 'Ares.dll.inj', 'ares.mix', 'license_ares.txt') { Copy-Item (Need (Join-Path $ares $f)) $bin }
Copy-Item (Need (Join-Path (Tool 'syringe') 'extracted/Syringe.exe')) $bin
Copy-Item (Need (Join-Path $Root 'tools/bin/net-qol/wsock32.dll')) $bin
Copy-Item (Need (Join-Path $Root 'tools/bin/launcher/Battle Lab.exe')) $bin

Copy-Item (Join-Path $Root 'mod/files') (Join-Path $Pay 'mod/files') -Recurse
# Licences: one file in the game folder covers every component we ship (Phobos, Ares, SyringeEx, cnc-ddraw, the
# network layer) and carries the GPL's source address; Ares's own text also ships as its zip has it.
$lic = Need (Join-Path $Pay 'mod/files/Battle Lab third-party licenses.txt')
$url = $Manifest.release.sourceUrl
if (-not $url) {
  Write-Warning 'tools/manifest.json release.sourceUrl is empty: the licences file says the source is not published yet. Set it before a public release (GPL-3.0).'
  $url = '(not published yet)'
}
$t = [IO.File]::ReadAllText($lic)
if (-not $t.Contains('@SOURCE_URL@')) { throw "no @SOURCE_URL@ in $lic" }
[IO.File]::WriteAllText($lic, $t.Replace('@SOURCE_URL@', $url), [Text.UTF8Encoding]::new($false))
foreach ($c in 'Phobos', 'Ares', 'SyringeEx', 'cnc-ddraw', 'Russo One', 'Barlow', 'libzt', 'GNU GENERAL PUBLIC LICENSE', 'GNU LESSER GENERAL PUBLIC LICENSE') {
  if (-not $t.Contains($c)) { throw "the licences file has no section for $c" }
}
Copy-Item (Join-Path $Root 'mod/overlays') (Join-Path $Pay 'mod/overlays') -Recurse
foreach ($f in 'install_apply.py', 'mix.py', 'makeart.py') { Copy-Item (Join-Path $Root "scripts/$f") (Join-Path $Pay 'scripts') }
Copy-Item (Join-Path $Root 'mod/VERSION') $Pay

$pin = $Manifest.sources | Where-Object id -eq 'python-embed-win32'
$py = Need (Join-Path $Root 'downloads/python-3.12.8-embed-win32.zip')
if ((Get-FileHash $py).Hash -ne $pin.sha256) { throw "sha256 mismatch: $py" }
Expand-Archive $py (Join-Path $Pay 'python') -Force

# Nothing that must never ship (identities, logs, test files) may have slipped in.
# The tests check looks only below the payload folder, so an -OutDir under a folder named tests still works.
$bad = Get-ChildItem $Pay -Recurse -File | Where-Object { $_.Name -match '^(identity\.(secret|public)|battlelab\.secret|friends\.(txt|public)|met\.txt|yrbot\.py|.*\.log|RA2MD\.INI\.before)$' -or $_.FullName.Substring($Pay.Length) -match '[\\/]tests[\\/]' }
if ($bad) { throw "refusing to package: $($bad.FullName -join ', ')" }

# No personal details in what players download (ticket push-clean-snapshot): the linker once wrote the Windows user's
# temp path into Phobos.pdb. Same scan as the public snapshot, over every staged file, UTF-8 and UTF-16.
# It also refuses files that come from the game (ticket test-release-game-file-guard).
& python -I (Join-Path $Root 'scripts/public-snapshot.py') --scan-dir $Pay
if ($LASTEXITCODE) { throw 'refusing to package: personal details or game files in the payload (above)' }

$zip = Join-Path $Stage 'payload.zip'
tar.exe -a -c -f $zip -C $Stage payload
if ($LASTEXITCODE) { throw 'tar failed' }
$stub = Need (Join-Path $Root 'tools/bin/installer/Battle Lab Setup.exe')
# One fixed name, so a download link to the latest release (.../releases/latest/download/BattleLab-Setup.exe) never
# changes; the version is in the exe's properties, the wizard and the release notes.
$out = Join-Path $Dist 'BattleLab-Setup.exe'
Remove-Item (Join-Path $Dist 'Battle Lab Setup *.exe') -ErrorAction SilentlyContinue   # builds from before the rename
Remove-Item "$out.sig" -ErrorAction SilentlyContinue   # an old signature never sits next to a new setup
Copy-Item $stub $out -Force
$z = [IO.File]::ReadAllBytes($zip)
$fs = [IO.File]::Open($out, 'Append')
try {
  $fs.Write($z, 0, $z.Length)
  $magic = [Text.Encoding]::ASCII.GetBytes('BLPAYLD1')
  $fs.Write($magic, 0, 8)
  $fs.Write([BitConverter]::GetBytes([uint64]$z.Length), 0, 8)
} finally { $fs.Close() }
$mb = [math]::Round((Get-Item $out).Length / 1MB, 1)
$hash = (Get-FileHash $out -Algorithm SHA256).Hash.ToLower()
# sha256sum format ("<hash> *<name>"): upload it next to the exe; `sha256sum -c` or Get-FileHash checks a download.
[IO.File]::WriteAllText("$out.sha256", "$hash *BattleLab-Setup.exe`n", [Text.UTF8Encoding]::new($false))

# The signature the launcher checks (launcher.c SignatureOk): ECDSA P-256 over SHA-256 of this statement, 64 bytes
# r||s (IEEE P1363, what .NET's SignHash and BCrypt use; not DER).
function Get-Statement([string]$fileHash) { [System.Security.Cryptography.SHA256]::HashData([Text.Encoding]::ASCII.GetBytes("BattleLab-Setup.exe`n$version`n$fileHash`n")) }
$k = [System.Security.Cryptography.CngKey]::Open($KeyName, $Ksp, $UserKey)
try {
  # A key with a password (release-key.ps1 -Protect, ticket o1si1ijo7pm2v075kcul): Windows asks for it here.
  $pol = $k.UIPolicy
  if ($pol -and ($pol.ProtectionLevel -band [System.Security.Cryptography.CngUIProtectionLevels]::ForceHighProtection)) {
    $h = [System.Diagnostics.Process]::GetCurrentProcess().MainWindowHandle
    if ($h -ne [IntPtr]::Zero) { try { $k.ParentWindowHandle = $h } catch { } }
    Write-Host "Windows will ask for the release key's password now."
  } else {
    throw "the release key '$KeyName' has no password (checked above; it changed while packing?)"
  }
  $ec = [System.Security.Cryptography.ECDsaCng]::new($k)
  $sig = $ec.SignHash((Get-Statement $hash))
  $ec.Dispose()
} finally { $k.Dispose() }
if ($sig.Length -ne 64) { throw "the signature is $($sig.Length) bytes, not 64" }
[IO.File]::WriteAllBytes("$out.sig", $sig)
# Check it as a player's launcher would: the file read back from disk, the committed public key, another code path.
$p = [System.Security.Cryptography.ECParameters]::new()
$p.Curve = [System.Security.Cryptography.ECCurve+NamedCurves]::nistP256
$q = [System.Security.Cryptography.ECPoint]::new()
$q.X = $pub[8..39]
$q.Y = $pub[40..71]
$p.Q = $q
$v = [System.Security.Cryptography.ECDsa]::Create($p)
try {
  $ok = $v.VerifyHash((Get-Statement (Get-FileHash $out -Algorithm SHA256).Hash.ToLower()), [IO.File]::ReadAllBytes("$out.sig"))
} finally { $v.Dispose() }
if (-not $ok) { Remove-Item "$out.sig"; throw 'the new signature does not verify with mod/launcher/release-pubkey.h: removed it' }
Write-Host "==> built $out (version $version, $mb MB, SHA-256 $hash), $out.sha256 and $out.sig (signed with $KeyName, checked)"
Write-Host "    Release: tag v$version, attach BattleLab-Setup.exe, BattleLab-Setup.exe.sha256 and BattleLab-Setup.exe.sig under exactly those names."
