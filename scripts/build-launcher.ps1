<#
.SYNOPSIS
  Builds the Battle Lab launcher (mod/launcher/launcher.c, x86 GUI exe) -> tools/bin/launcher/Battle Lab.exe.
  It starts Play.cmd with no console window (Syringe's console listed Syringe/Ares/Phobos versions) and shows a
  "Battle Lab" loading card until the game's window appears (board izndoop). setup.ps1 -Apply installs it.
  Updates are only installed when their signature verifies with Battle Lab's release key, whose public half
  (mod/launcher/release-pubkey.h, scripts/release-key.ps1) is built in (board sec-update-signing).
.PARAMETER TestPubKey
  Test builds only (scripts/test-launcher.py): the hex of a throwaway key's 72-byte BCRYPT_ECCPUBLIC_BLOB, built in
  instead of the release key (compile-time YRQOL_TEST_KEY). Needs -OutDir; never writes tools/bin/launcher.
.PARAMETER OutDir
  Where the test build goes (with -TestPubKey).
#>
param([string]$TestPubKey, [string]$OutDir)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Src  = Join-Path $Root 'mod\launcher\launcher.c'
$Out  = Join-Path $Root 'tools\bin\launcher'
$keyDef = ''
if ($TestPubKey -or $OutDir) {
  # a test build: its own folder and a throwaway key, never the release launcher's place
  if (-not ($TestPubKey -and $OutDir)) { throw '-TestPubKey and -OutDir go together' }
  if ($TestPubKey -notmatch '^45435331200000[0-9a-fA-F]{130}$') { throw '-TestPubKey must be the hex of a 72-byte ECDSA P-256 public blob' }
  $Out = [IO.Path]::GetFullPath($OutDir)
  if ($Out.TrimEnd('\') -ieq [IO.Path]::GetFullPath((Join-Path $Root 'tools\bin\launcher')).TrimEnd('\')) { throw 'a test build never goes to tools/bin/launcher' }
  $keyDef = '/DYRQOL_TEST_KEY'
} elseif (-not (Test-Path (Join-Path $Root 'mod\launcher\release-pubkey.h'))) {
  throw 'mod/launcher/release-pubkey.h is missing: it is committed; on the release PC scripts/release-key.ps1 writes it'
}
$Obj  = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $Obj | Out-Null
if ($keyDef) {
  $b = for ($i = 0; $i -lt 144; $i += 2) { '0x' + $TestPubKey.Substring($i, 2).ToLower() }
  "// test build only (build-launcher.ps1 -TestPubKey): a throwaway key, never Battle Lab's release key`nstatic const unsigned char k_releasePub[72] = { $($b -join ', ') };`n" |
    Set-Content -Encoding ascii -NoNewline (Join-Path $Obj 'test_pubkey.h')
}
$version = (Get-Content -Raw (Join-Path $Root 'mod/VERSION')).Trim()
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'
# The Battlelab icon (mod/icon/Battlelab.ico, scripts/build-icon.py) as icon 1: Explorer, shortcuts and the window.
$ico = (Join-Path $Root 'mod/icon/Battlelab.ico').Replace('\', '/')
$rc = Join-Path $Obj 'icon.rc'
# Version details (board c89d9sb): what Explorer's Properties > Details, Task Manager and the firewall prompt show.
$vnum = (@($version -split '[^0-9]+' | Where-Object { $_ }) + 0, 0, 0, 0)[0..3] -join ','
# launcher_gen.h (version, addresses, "What's new") and the fonts (Russo One RCDATA 2, Barlow 3-5).
$font = & (Join-Path $PSScriptRoot 'skin-gen.ps1') -OutDir $Obj
$fontRc = $font
@"
1 ICON "$ico"
$fontRc
1 VERSIONINFO
FILEVERSION $vnum
PRODUCTVERSION $vnum
FILEOS 0x4
FILETYPE 0x1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "Battle Lab"
      VALUE "FileDescription", "Battle Lab: Yuri's Revenge"
      VALUE "FileVersion", "$version"
      VALUE "InternalName", "Battle Lab"
      VALUE "OriginalFilename", "Battle Lab.exe"
      VALUE "ProductName", "Battle Lab: Yuri's Revenge"
      VALUE "ProductVersion", "$version"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"@ | Set-Content -Encoding ascii $rc
# A batch file: the repo path has an apostrophe, which a one-line cmd /c string mangles.
$bat = Join-Path $Obj 'build.cmd'
@"
@echo off
call "$vcvars" x86 >nul || exit /b 1
rc /nologo /fo"$Obj\icon.res" "$rc" || exit /b 1
cl /nologo /O2 /MT /W3 /utf-8 /DUNICODE /D_UNICODE $keyDef /DYRQOL_VERSION=\"$version\" /I"$Obj" /Fo"$Obj\\" /Fe"$Out\Battle Lab.exe" "$Src" "$Obj\icon.res" /link /NOLOGO /SUBSYSTEM:WINDOWS /DEPENDENTLOADFLAG:0x800 user32.lib gdi32.lib shell32.lib msimg32.lib winhttp.lib bcrypt.lib advapi32.lib || exit /b 1
"@ | Set-Content -Encoding ascii $bat
& cmd /c "`"$bat`""
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
$h = (Get-FileHash (Join-Path $Out 'Battle Lab.exe') -Algorithm SHA256).Hash
if ($keyDef) { Write-Host "==> built a TEST launcher (throwaway update key) in $Out (SHA-256 $h)" }
else { Write-Host "==> built tools/bin/launcher/Battle Lab.exe (SHA-256 $h)" }
