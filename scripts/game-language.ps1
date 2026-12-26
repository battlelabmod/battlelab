# Dot-sourced by run-tests.ps1: the dev copy's game in another language for one run.
# The language files (text, voices, pictures, films) of a game in that language are put in the Game folder; the English
# ones wait in Game\lang-english and go back afterwards. A run that was killed leaves them there: the next run puts them back first.
$GameLangDir = 'C:\Games\Battle Lab\Game'
$GameLangStore = Join-Path $GameLangDir 'lang-english'
$GameLangFiles = 'langmd.mix', 'language.mix', 'MOVIES01.MIX', 'MOVIES02.MIX', 'movmd03.mix'
$GameLangs = @{ de = @('german', 2); fr = @('french', 3); ko = @('koreana', 8); zh = @('tchinese', 9) }   # folder, number in ra2md.csf

# The game in this language (C:\BattleLab-lang), or $null when its files are missing or are another language's.
function Get-GameLanguageFolder([string]$Code, [string]$Games = 'C:\BattleLab-lang') {
  $name, $number = $GameLangs[$Code]
  if (-not $name) { return $null }
  $src = Join-Path $Games $name
  if ($GameLangFiles | Where-Object { -not (Test-Path (Join-Path $src $_)) }) { return $null }
  $csf = Join-Path ([IO.Path]::GetTempPath()) "yrqol-lang-$PID.csf"
  python -I (Join-Path $PSScriptRoot 'mix.py') extract "$src\langmd.mix/ra2md.csf" $csf | Out-Null
  if (-not (Test-Path $csf)) { return $null }
  $got = [BitConverter]::ToInt32([IO.File]::ReadAllBytes($csf), 20)
  Remove-Item $csf -Force
  if ($got -eq $number) { $src } else { $null }
}

function Restore-GameLanguage {
  if (-not (Test-Path $GameLangStore)) { return }
  foreach ($f in Get-ChildItem $GameLangStore -File) {
    # A game that was only just stopped can hold its language files a moment longer ("file already exists").
    for ($try = 1; ; $try++) {
      try { Move-Item $f.FullName (Join-Path $GameLangDir $f.Name) -Force -ErrorAction Stop; break }
      catch { if ($try -ge 20) { throw }; Start-Sleep -Milliseconds 250 }
    }
  }
  Remove-Item $GameLangStore -Force
  Write-Host '==> the game is back in English'
}

function Set-GameLanguage([string]$Source) {
  Restore-GameLanguage
  New-Item -ItemType Directory -Force $GameLangStore | Out-Null
  foreach ($f in $GameLangFiles) {
    Move-Item (Join-Path $GameLangDir $f) (Join-Path $GameLangStore $f)
    Copy-Item (Join-Path $Source $f) (Join-Path $GameLangDir $f)
  }
}
