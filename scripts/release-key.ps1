<#
.SYNOPSIS
  Creates Battle Lab's release signing key once, and writes its public half to mod/launcher/release-pubkey.h
  (board sec-update-signing).
.DESCRIPTION
  The key is an ECDSA P-256 key named "BattleLabRelease" in the Windows key store of the current user (CNG,
  Microsoft Software Key Storage Provider), created non-exportable: the private half never leaves this PC and is
  never written to any file. package-release.ps1 signs every release with it; the launcher (mod/launcher/launcher.c,
  built by build-launcher.ps1) has the public half built in and refuses an update whose signature doesn't verify.

  With the key already there it is left alone and only the public file is written again from it. -Replace deletes
  the key and makes a new one: every launcher already out then refuses every later update (ENGINE-NOTES "Launcher",
  "Release signing"), so only do it when the old key is lost or stolen.
.PARAMETER Replace
  Delete an existing key of that name and create a new one.
.PARAMETER Check
  Change nothing: say whether the key exists, whether it has a password, and (for the release key) whether
  mod/launcher/release-pubkey.h is its public half.
.PARAMETER Protect
  The new key gets a password (ticket o1si1ijo7pm2v075kcul): Windows asks for one when the key is made, and asks for
  it again at every signing (CNG strong key protection, CngUIProtectionLevels.ForceHighProtection). A key's password
  can only be chosen when it is made, so the release key gets one only with -Replace -Protect, which product runs.
.PARAMETER OldFingerprint
  With -Replace of the release key: the fingerprint -Check / ENGINE-NOTES give for the key being deleted. Without
  it, or when it doesn't match, nothing is deleted. -Replace of the release key also needs a person at the PC.
.PARAMETER Name
  A throwaway test key instead of the release key (any name but BattleLabRelease). It never writes
  mod/launcher/release-pubkey.h and never touches the release key.
.PARAMETER TestSign
  Sign a test hash with the key the way package-release.ps1 does, and check the signature with the key's public half.
  With a password, Windows asks for it.
.PARAMETER Delete
  Delete the test key named by -Name (refused for the release key).
.EXAMPLE
  # Try a password key without touching the release key (Windows asks for a password twice: to set it, to sign):
  scripts/release-key.ps1 -Name BattleLabTest -Protect; scripts/release-key.ps1 -Name BattleLabTest -TestSign; scripts/release-key.ps1 -Name BattleLabTest -Delete
#>
#Requires -Version 7  # PowerShell 7 (pwsh): Windows PowerShell 5.1 lacks the .NET calls these use
param([switch]$Replace, [switch]$Check, [switch]$Protect, [string]$Name = 'BattleLabRelease', [switch]$TestSign, [switch]$Delete, [string]$OldFingerprint)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$ReleaseName = 'BattleLabRelease'
$KeyName = $Name
# CNG key names ignore case: any spelling of the release key's name is the release key (security review, 2026-12-05)
if ($KeyName -ieq $ReleaseName -and $KeyName -cne $ReleaseName) { throw "-Name ${KeyName}: that is the release key's name in other letters (key names ignore case)" }
$IsRelease = ($KeyName -ieq $ReleaseName)
if (-not $IsRelease -and $KeyName -notmatch '^[A-Za-z0-9_-]{3,40}$') { throw "-Name: letters, digits, _ and - only (3-40)" }
if ($IsRelease -and $Delete) { throw "-Delete is for test keys only; the release key is replaced with -Replace" }
$Out = Join-Path $Root 'mod/launcher/release-pubkey.h'
$C = [System.Security.Cryptography.CngKey]
$Ksp = [System.Security.Cryptography.CngProvider]::MicrosoftSoftwareKeyStorageProvider
$UserScope = [System.Security.Cryptography.CngKeyOpenOptions]::UserKey

function Get-PubBlob($key) {
  # BCRYPT_ECCPUBLIC_BLOB: "ECS1" (0x31534345), cbKey = 32, X, Y. Exporting the public half is always allowed.
  $blob = $key.Export([System.Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
  if ($blob.Length -ne 72 -or [BitConverter]::ToUInt32($blob, 0) -ne 0x31534345 -or [BitConverter]::ToUInt32($blob, 4) -ne 32) {
    throw "the key's public half isn't an ECDSA P-256 public blob ($($blob.Length) bytes)"
  }
  $blob
}

function Write-PubHeader([byte[]]$blob) {
  $fp = ([System.Security.Cryptography.SHA256]::HashData($blob[8..71]) | ForEach-Object { $_.ToString('x2') }) -join ''
  $rows = for ($i = 0; $i -lt 72; $i += 12) { "`t" + (($blob[$i..($i + 11)] | ForEach-Object { '0x' + $_.ToString('x2') }) -join ', ') + ',' }
  $text = @"
// Battle Lab release signing key: the PUBLIC half only (written by scripts/release-key.ps1; board sec-update-signing).
// The private half is the non-exportable CNG key "$KeyName" (Microsoft Software Key Storage Provider) in the release
// PC's user profile; scripts/package-release.ps1 signs each release with it. launcher.c verifies BattleLab-Setup.exe.sig
// against this key (ECDSA P-256, a BCRYPT_ECCPUBLIC_BLOB: "ECS1", key length 32, then X and Y, big-endian).
// Fingerprint, SHA-256 of X and Y: $fp
static const unsigned char k_releasePub[72] = {
$($rows -join "`n")
};
"@
  [IO.File]::WriteAllText($Out, $text.Replace("`r`n", "`n") + "`n", [Text.UTF8Encoding]::new($false))
  Write-Host "==> wrote mod/launcher/release-pubkey.h (fingerprint $fp)"
}

function Get-HasPassword($key) {
  $pol = $key.UIPolicy
  $pol -and ($pol.ProtectionLevel -band [System.Security.Cryptography.CngUIProtectionLevels]::ForceHighProtection)
}

function Set-Owner($key) {
  # the password box belongs to this console window when there is one
  $h = [System.Diagnostics.Process]::GetCurrentProcess().MainWindowHandle
  if ($h -ne [IntPtr]::Zero) { try { $key.ParentWindowHandle = $h } catch { } }
}

$exists = $C::Exists($KeyName, $Ksp, $UserScope)
if ($Delete) {
  if (-not $exists) { Write-Host "no key named ${KeyName}: nothing deleted"; exit 0 }
  $old = $C::Open($KeyName, $Ksp, $UserScope)
  $old.Delete()
  Write-Host "==> deleted test key $KeyName"
  exit 0
}
if ($TestSign) {
  if (-not $exists) { Write-Host "no key named $KeyName in this user's key store"; exit 1 }
  $k = $C::Open($KeyName, $Ksp, $UserScope)
  try {
    Set-Owner $k
    $blob = Get-PubBlob $k
    if (Get-HasPassword $k) { Write-Host "Windows will ask for the password of key $KeyName now." }
    $hash = [System.Security.Cryptography.SHA256]::HashData([Text.Encoding]::ASCII.GetBytes("BattleLab-Setup.exe`n0.0.0`ntest`n"))
    $ec = [System.Security.Cryptography.ECDsaCng]::new($k)
    try { $sig = $ec.SignHash($hash) } finally { $ec.Dispose() }
  } finally { $k.Dispose() }
  $p = [System.Security.Cryptography.ECParameters]::new()
  $p.Curve = [System.Security.Cryptography.ECCurve+NamedCurves]::nistP256
  $q = [System.Security.Cryptography.ECPoint]::new(); $q.X = $blob[8..39]; $q.Y = $blob[40..71]; $p.Q = $q
  $v = [System.Security.Cryptography.ECDsa]::Create($p)
  try { $ok = ($sig.Length -eq 64) -and $v.VerifyHash($hash, $sig) } finally { $v.Dispose() }
  if ($ok) { Write-Host "SIGNED ok: key $KeyName signed a test hash and its public half verifies it"; exit 0 }
  Write-Host "SIGN FAILED: the test signature from $KeyName does not verify"; exit 1
}
if ($Check) {
  if (-not $exists) { Write-Host "no key named $KeyName in this user's key store"; exit 1 }
  $k = $C::Open($KeyName, $Ksp, $UserScope)
  try { $blob = Get-PubBlob $k; $pw = Get-HasPassword $k } finally { $k.Dispose() }
  Write-Host ("key $KeyName " + $(if ($pw) { 'has a password (Windows asks for it at every signing)' } else { 'has NO password' }))
  if (-not $IsRelease) { exit 0 }
  $want = (($blob | ForEach-Object { '0x' + $_.ToString('x2') }) -join ',')
  $have = if (Test-Path $Out) { ([regex]::Matches((Get-Content -Raw $Out).Split('{')[1], '0x[0-9a-f]{2}') | ForEach-Object Value) -join ',' } else { '' }
  if ($have -eq $want) { Write-Host "key $KeyName exists and mod/launcher/release-pubkey.h is its public half"; exit 0 }
  Write-Host "key $KeyName exists but mod/launcher/release-pubkey.h is NOT its public half"; exit 1
}

if ($IsRelease -and ($Replace -or -not $exists)) {
  # Making (or remaking) the release key (security review 2026-12-05, ticket o1si1ijo7pm2v075kcul): only with a
  # password, and only by a person typing at a real console. [Environment]::UserInteractive is true in any shell a
  # tool starts, so it proves nothing; a tool's stdin is a pipe or nothing, so a typed code does.
  if (-not $Protect) { throw "the release key is only made with a password: add -Protect" }
  if ([Console]::IsInputRedirected) { throw "making the release key needs a person typing at the PC (input is redirected)" }
  $code = Get-Random -Minimum 1000 -Maximum 10000
  $typed = Read-Host "This deletes/creates the release signing key. Type $code to go on"
  if ("$typed".Trim() -ne "$code") { throw "not confirmed: nothing changed" }
}
if ($exists -and $Replace -and $IsRelease) {
  # The release key can't be backed up: deleting it is final, so ask for proof that the right one is meant.
  $cur = $C::Open($KeyName, $Ksp, $UserScope)
  try { $curBlob = Get-PubBlob $cur } finally { $cur.Dispose() }
  $curFp = ([System.Security.Cryptography.SHA256]::HashData($curBlob[8..71]) | ForEach-Object { $_.ToString('x2') }) -join ''
  if ($OldFingerprint.Trim().ToLower() -ne $curFp) { throw "-Replace deletes the release key for good: give -OldFingerprint $curFp to confirm" }
}
if ($exists -and $Replace) {
  Write-Warning "deleting the existing $KeyName key: launchers built with its public half will refuse every update signed by the new one"
  $old = $C::Open($KeyName, $Ksp, $UserScope)
  $old.Delete()   # also disposes it
  $exists = $false
}
if ($exists) {
  if ($Protect) { throw "key $KeyName already exists; a password can only be given to a new key (-Replace -Protect)" }
  Write-Host "key $KeyName already exists in this user's key store: kept (use -Replace to make a new one)"
  $k = $C::Open($KeyName, $Ksp, $UserScope)
} else {
  $p = [System.Security.Cryptography.CngKeyCreationParameters]::new()
  $p.Provider = $Ksp
  $p.ExportPolicy = [System.Security.Cryptography.CngExportPolicies]::None   # the private half can't be exported
  $p.KeyUsage = [System.Security.Cryptography.CngKeyUsages]::Signing
  $p.KeyCreationOptions = [System.Security.Cryptography.CngKeyCreationOptions]::None   # the current user's store
  if ($Protect) {
    # Strong key protection: Windows asks for a new password now and for it again at every use of the key.
    $p.UIPolicy = [System.Security.Cryptography.CngUIPolicy]::new(([System.Security.Cryptography.CngUIProtectionLevels]::ProtectKey -bor [System.Security.Cryptography.CngUIProtectionLevels]::ForceHighProtection), 'Battle Lab signing key', 'Signs Battle Lab releases.')
    $h = [System.Diagnostics.Process]::GetCurrentProcess().MainWindowHandle
    if ($h -ne [IntPtr]::Zero) { $p.ParentWindowHandle = $h }
    Write-Host "Windows will ask you to choose the password for key $KeyName now."
  }
  $k = $C::Create([System.Security.Cryptography.CngAlgorithm]::ECDsaP256, $KeyName, $p)
  Write-Host ("==> created key $KeyName (ECDSA P-256, non-exportable, this user's key store" + $(if ($Protect) { ', password at every signing)' } else { ')' }))
}
try {
  if ($k.ExportPolicy -ne [System.Security.Cryptography.CngExportPolicies]::None) { Write-Warning "key $KeyName allows export ($($k.ExportPolicy))" }
  if ($Protect -and -not (Get-HasPassword $k)) { Write-Warning "key $KeyName was made without the password policy" }
  if ($IsRelease) { Write-PubHeader (Get-PubBlob $k) }
  else { Write-Host "test key: mod/launcher/release-pubkey.h left alone" }
} finally { $k.Dispose() }
