<#
.SYNOPSIS
  Records the website's video loops with the game in another language (ticket site-videos-per-language).
  Puts that language's ra2md.csf loose in the dev copy's game folder (the game's text and, through it, the mod's),
  runs the loop tests in background mode, and takes the file away again. The raws stay in tests/out/<run>.
.EXAMPLE
  & scripts/record-lang-loops.ps1 -Lang de,fr -Loops '9t','9i','9f','9u'   # quoted: PowerShell reads a bare 9u as the number 9
#>
param([string[]]$Lang = @('de', 'fr', 'ko', 'zh'), [string[]]$Loops = @('9t', '9i', '9f', '9u'),
      [string]$Games = 'C:\BattleLab-lang', [string]$GameDir = 'E:\Games\Battle Lab\Game')
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$folder = @{ de = 'german'; fr = 'french'; ko = 'koreana'; zh = 'tchinese' }
# 9i's chat, per language: Boris, Yuri, Tanya (typed, so ASCII), Boris, Yuri.
$chat = @{
  de = @('Guten Abend, Genossen!', 'Ich wusste, dass du das sagst.', 'diesmal kein rush', 'Was heißt hier Rush?', 'Keine Sorge. Ich weiß schon, wer gewinnt.')
  fr = @('Bonsoir, camarades !', 'Je savais que tu dirais ça.', 'pas de rush cette fois', 'Définis « rush ».', 'Du calme. Je sais déjà qui va gagner.')
  ko = @('안녕, 동지들!', '그 말 할 줄 알았어.', 'no rush', '러시의 기준이 뭔데?', '걱정 마. 누가 이길지 이미 알아.')
  zh = @('晚上好，同志們！', '我就知道你會這麼說。', 'no rush', '怎樣才算快攻？', '放心，我已經知道誰會贏。')
}
$en = @('Evening, comrades!', 'I knew you were going to say that.', 'no rushing this time', 'Define rushing.', 'Relax. I already know who wins.')
$csf = Join-Path $GameDir 'ra2md.csf'
if (Test-Path $csf) { throw "$csf is already there: another session's test? Look before deleting it." }
$made = @()
try {
  foreach ($l in $Lang) {
    $src = Join-Path $Games "$($folder[$l])\langmd.mix/ra2md.csf"
    python -I (Join-Path $PSScriptRoot 'mix.py') extract $src $csf | Out-Null
    if ($LASTEXITCODE -or -not (Test-Path $csf)) { throw "no ra2md.csf for $l" }
    $only = @()
    foreach ($t in $Loops) {
      if ($t -ne '9i') { $only += $t; continue }
      # 9i with this language's chat lines, as a test file of its own for the run
      $text = Get-Content (Join-Path $Root 'tests\9i-loop-room-chat.yrt') -Raw -Encoding utf8
      foreach ($i in 0, 1, 3, 4) {
        $text = $text.Replace("$($en[$i].Replace(' ', '_'))@", "$($chat[$l][$i].Replace(' ', '_'))@")
        $text = $text.Replace("peerhas said $(($en[$i] -split ' ')[0].TrimEnd(',', '.'))", "peerhas said $(($chat[$l][$i] -split ' ')[0])")
        $text = $text.Replace("peerhas @b said $(($en[$i] -split ' ')[0].TrimEnd(',', '.'))", "peerhas @b said $(($chat[$l][$i] -split ' ')[0])")
      }
      $typed = { param($s) ($s.ToCharArray() | ForEach-Object { 'key ' + $(if ($_ -eq ' ') { 'space' } else { $_ }) }) -join "`n" }
      $text = $text.Replace("`r", '').Replace((& $typed $en[2]), (& $typed $chat[$l][2]))
      $f = Join-Path $Root "tests\9i-lang-$l.yrt"
      [IO.File]::WriteAllText($f, $text)
      $made += $f
      $only += "9i-lang-$l"
    }
    Write-Host "==> $l"
    & (Join-Path $PSScriptRoot 'run-tests.ps1') -Only $only -Background -Brief
    Remove-Item $csf -Force
  }
} finally {
  if (Test-Path $csf) { Remove-Item $csf -Force -ErrorAction Continue }
  $made | Where-Object { Test-Path $_ } | Remove-Item -Force
}
