<#
.SYNOPSIS
  Builds the installer program (mod/installer/installer.c, x86 GUI exe) -> tools/bin/installer/Battle Lab Setup.exe.
  On its own it has no payload: scripts/package-release.ps1 appends one and writes dist/BattleLab-Setup.exe.
  For a quick look without packaging: "Battle Lab Setup.exe" --payload-dir dist/stage/payload
#>
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Src  = Join-Path $Root 'mod\installer\installer.c'
$Out  = Join-Path $Root 'tools\bin\installer'
$Obj  = Join-Path $Out 'obj'
New-Item -ItemType Directory -Force $Obj | Out-Null
$version = (Get-Content -Raw (Join-Path $Root 'mod/VERSION')).Trim()
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'
# Common Controls 6 (themed buttons and progress bar), and asInvoker (it installs per user; only the firewall rule asks for admin).
$manifest = Join-Path $Obj 'installer.manifest'
@'
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security></trustInfo>
  <dependency><dependentAssembly><assemblyIdentity type="win32" name="Microsoft.Windows.Common-Controls" version="6.0.0.0" processorArchitecture="*" publicKeyToken="6595b64144ccf1df" language="*"/></dependentAssembly></dependency>
</assembly>
'@ | Set-Content -Encoding utf8 $manifest
# The Battlelab icon (mod/icon/Battlelab.ico, scripts/build-icon.py) as icon 1: Explorer, shortcuts and the window.
$ico = (Join-Path $Root 'mod/icon/Battlelab.ico').Replace('\', '/')
$rc = Join-Path $Obj 'icon.rc'
# Version details (board c89d9sb): what Explorer's Properties > Details and the "Open file" prompt show.
$vnum = (@($version -split '[^0-9]+' | Where-Object { $_ }) + 0, 0, 0, 0)[0..3] -join ','
# The launcher's look (mod/launcher/skin.h): launcher_gen.h and the fonts (Russo One RCDATA 2, Barlow 3-5).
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
      VALUE "FileDescription", "Battle Lab: Yuri's Revenge Setup"
      VALUE "FileVersion", "$version"
      VALUE "InternalName", "Battle Lab Setup"
      VALUE "OriginalFilename", "Battle Lab Setup.exe"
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
cl /nologo /O2 /MT /W3 /utf-8 /DUNICODE /D_UNICODE /DYRQOL_VERSION=\"$version\" /I"$Obj" /Fo"$Obj\\" /Fe"$Out\Battle Lab Setup.exe" "$Src" "$Obj\icon.res" /link /NOLOGO /SUBSYSTEM:WINDOWS /DEPENDENTLOADFLAG:0x800 msimg32.lib /MANIFEST:EMBED /MANIFESTINPUT:"$manifest" user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib comctl32.lib advapi32.lib uuid.lib bcrypt.lib || exit /b 1
"@ | Set-Content -Encoding ascii $bat
& cmd /c "`"$bat`""
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
Write-Host "==> built tools/bin/installer/Battle Lab Setup.exe"
