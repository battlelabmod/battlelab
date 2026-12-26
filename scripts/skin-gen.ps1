<#
.SYNOPSIS
  Writes launcher_gen.h for the launcher and the setup (mod/launcher/launcher.c, mod/installer/installer.c), which
  share one look (mod/launcher/skin.h). Called by build-launcher.ps1 and build-installer.ps1.
  In it: the version (mod/VERSION), the GitHub and website addresses (tools/manifest.json "release": sourceUrl,
  websiteUrl; empty = that button is greyed and the update check says it isn't set up), the "What's new" lines (the
  "### Highlights" bullets of CHANGELOG.md's top section, else the first short line of each area) and which fonts are on disk to embed (Russo One, Barlow;
  each checked against its pin in tools/manifest.json).
  Returns the resource script lines that embed them ('' when none is there: system fonts are used instead).
#>
param([Parameter(Mandatory)][string]$OutDir, [string]$Changelog = '')
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$version = (Get-Content -Raw (Join-Path $Root 'mod/VERSION')).Trim()
$release = (Get-Content -Raw (Join-Path $Root 'tools/manifest.json') | ConvertFrom-Json).release

# A C wide-string literal: backslash and quote escaped, anything outside ASCII as \uXXXX.
function CStr([string]$s) {
  $sb = [Text.StringBuilder]::new()
  foreach ($ch in $s.ToCharArray()) {
    $n = [int]$ch
    if ($ch -eq '\' -or $ch -eq '"') { [void]$sb.Append('\').Append($ch) }
    elseif ($n -lt 32) { [void]$sb.Append(' ') }
    elseif ($n -gt 126) { [void]$sb.AppendFormat('\u{0:x4}', $n) }
    else { [void]$sb.Append($ch) }
  }
  'L"' + $sb.ToString() + '"'
}

# "What's new": the bullets of the top section's "### Highlights" (hand-picked, only the biggest points; product,
# 2026-11-30). A release without one falls back to the first bullet of each area that is
# short enough for the home page: a ticket's long line at the top of an area is passed over, not cut or left out
# of the page.
$news = @(); $highlights = @()
$inTop = $false; $want = $false; $inHigh = $false
$NewsMax = 160   # letters: at most three lines of the page in any language
if (-not $Changelog) { $Changelog = Join-Path $Root 'CHANGELOG.md' }
foreach ($line in Get-Content -Encoding utf8 $Changelog) {
  if ($line -like '## *') { if ($inTop) { break }; $inTop = $true; continue }
  if (-not $inTop) { continue }
  if ($line -like '### *') { $inHigh = ($line.Trim() -eq '### Highlights'); $want = -not $inHigh; continue }
  if ($line -like '- *') {
    if ($inHigh) { $highlights += $line.Substring(2).Trim() }
    elseif ($want -and $line.Substring(2).Trim().Length -le $NewsMax) { $news += $line.Substring(2).Trim(); $want = $false }
  }
}
if ($highlights.Count) { $news = $highlights }
$news = @($news | Select-Object -First 6)

# The fonts to embed (resource id, file, define): each only when it is on disk and matches the manifest's pin.
$sources = (Get-Content -Raw (Join-Path $Root 'tools/manifest.json') | ConvertFrom-Json).sources
# A second git worktree with no downloads/ (the queue runner's lane folder) takes the main folder's: the pin check
# below still applies, so the lane's builds embed the same fonts and its text-fit checks match the main folder's.
$fontRoots = @($Root)
$common = (& git -c 'safe.directory=*' -C $Root rev-parse --path-format=absolute --git-common-dir 2>$null)
if ($common -and (Split-Path $common -Leaf) -eq '.git') {
  $main = Split-Path $common -Parent
  if ($main -and (Resolve-Path $main).Path -ne (Resolve-Path $Root).Path) { $fontRoots += $main }
}
function PinnedFont([string]$id, [string]$name) {
  $s = $sources | Where-Object id -eq $id
  $path = Join-Path $Root "downloads/$($s.fetchDir)/$name"
  foreach ($r in $fontRoots) {
    $p = Join-Path $r "downloads/$($s.fetchDir)/$name"
    if (Test-Path $p) { $path = $p; if ($r -ne $Root) { Write-Host "fonts: the main folder's downloads/$($s.fetchDir)/$name (this worktree has none)" }; break }
  }
  $want = if ($s.files) { ($s.files | Where-Object { (Split-Path $_.url -Leaf) -eq $name }).sha256 } else { $s.sha256 }
  if (-not (Test-Path $path)) { Write-Warning "downloads/$($s.fetchDir)/$name is missing (setup.ps1 -Fetch): the launcher falls back to a system font"; return '' }
  if ((Get-FileHash $path -Algorithm SHA256).Hash -ne $want) { throw "downloads/$($s.fetchDir)/$name does not match its pin in tools/manifest.json" }
  $path
}
$font = PinnedFont 'russo-one' 'RussoOne-Regular.ttf'
$haveFont = [bool]$font
$barlow = @('Barlow-Regular.ttf', 'Barlow-Medium.ttf', 'Barlow-SemiBold.ttf' | ForEach-Object { PinnedFont 'barlow' $_ })
$haveBarlow = -not ($barlow -contains '')
$h = @("// Written by scripts/skin-gen.ps1: do not edit.",
  "#define GEN_VERSION $(CStr $version)",
  "#define GEN_SOURCE_URL $(CStr ([string]$release.sourceUrl))",
  "#define GEN_WEBSITE_URL $(CStr ([string]$release.websiteUrl))",
  "#define GEN_DISCORD_URL $(CStr ([string]$release.discordUrl))")
if ($haveFont) { $h += '#define GEN_HAVE_FONT 1' }
if ($haveBarlow) { $h += '#define GEN_HAVE_BARLOW 1' }
$h += "#define GEN_NEWS_COUNT $($news.Count)"
$h += 'static const wchar_t* const k_news[] = {'
foreach ($n in $news) { $h += "  $(CStr $n)," }
$h += '  L"" };'
New-Item -ItemType Directory -Force $OutDir | Out-Null
$h | Set-Content -Encoding ascii (Join-Path $OutDir 'launcher_gen.h')
# The texts in the game's languages (mod/lang/launcher), for mod/launcher/lang.h.
& python -I -X utf8 (Join-Path $PSScriptRoot 'launcher-lang.py') header (Join-Path $OutDir 'launcher_lang.h')
if ($LASTEXITCODE) { throw "launcher-lang.py failed ($LASTEXITCODE)" }
# The resource script lines for the fonts: Russo One as RCDATA 2, Barlow Regular / Medium / SemiBold as 3 / 4 / 5.
$rc = @()
if ($haveFont) { $rc += "2 RCDATA `"$($font.Replace('\', '/'))`"" }
if ($haveBarlow) { for ($i = 0; $i -lt 3; $i++) { $rc += "$($i + 3) RCDATA `"$($barlow[$i].Replace('\', '/'))`"" } }
$rc -join "`n"
