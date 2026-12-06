# Build the 2-home network test zip for a friend (board ticket mp-zerotier-proto).
# Needs src/libzt and tools/bin/ztproto-x64/libzt.lib (tools/ztproto/build.cmd x64).
# Output: tools/bin/YRQoL-network-test.zip
$ErrorActionPreference = 'Stop'
$Root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$Z    = Join-Path $Root 'src\libzt'
$Out  = Join-Path $Root 'tools\bin'
$Stage = Join-Path $Out 'YRQoL-network-test'

cmd /c "`"$PSScriptRoot\relink.cmd`" x64"
if ($LASTEXITCODE) { throw 'relink failed' }

if (Test-Path $Stage) { Remove-Item $Stage -Recurse -Force }
New-Item -ItemType Directory -Force (Join-Path $Stage 'licenses') | Out-Null
Copy-Item (Join-Path $Out 'ztproto-x64\ztping.exe') $Stage
Copy-Item (Join-Path $PSScriptRoot 'package\*') $Stage
# batch files and the readme must have Windows line endings
foreach ($f in Get-ChildItem $Stage -File | Where-Object Extension -in '.cmd', '.txt') {
  $lines = Get-Content $f.FullName
  [IO.File]::WriteAllText($f.FullName, (($lines -join "`r`n") + "`r`n"))
}
$lic = @{
  'libzt-LICENSE.txt'            = 'LICENSE.txt'
  'libzt-THIRDPARTY.txt'         = 'ext\THIRDPARTY.txt'
  'ZeroTierOne-LICENSE.txt'      = 'ext\ZeroTierOne\LICENSE.txt'
  'lwIP-COPYING.txt'             = 'ext\lwip\COPYING'
  'miniupnpc-LICENSE.txt'        = 'ext\ZeroTierOne\ext\miniupnpc\LICENSE'
  'libnatpmp-LICENSE.txt'        = 'ext\ZeroTierOne\ext\libnatpmp\LICENSE'
  'concurrentqueue-LICENSE.txt'  = 'ext\concurrentqueue\LICENSE.md'
}
foreach ($k in $lic.Keys) { Copy-Item (Join-Path $Z $lic[$k]) (Join-Path $Stage "licenses\$k") }

$Zip = Join-Path $Out 'YRQoL-network-test.zip'
if (Test-Path $Zip) { Remove-Item $Zip -Force }
Compress-Archive -Path $Stage -DestinationPath $Zip
Get-Item $Zip | Select-Object FullName, Length
