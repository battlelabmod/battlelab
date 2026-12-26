# Dot-sourced by the build scripts whose output players download (build-phobos, build-cnc-ddraw, build-net).
#
# The compiler and linker write the source folder's full path into what they build: __FILE__ strings, the PDB path
# in each DLL's debug record, and every source file's path in Phobos.pdb, which ships. So a build made in the
# repository's own folder tells players where that folder is on this PC. Invoke-FromNeutralDrive maps the
# repository to a spare drive letter (subst: this Windows user only, no admin; it stays until sign-out) and runs the same
# script again from there, so the paths read "B:\src\phobos\..." and nothing else.
#
#   . (Join-Path $PSScriptRoot 'neutral-drive.ps1')
#   if (Invoke-FromNeutralDrive $PSCommandPath $PSBoundParameters) { return }
#
# Returns $true when it ran the script from the mapped drive (the caller returns), $false when the caller should
# go on itself: already on the mapped drive, or the repository already sits in a drive's root.

function Invoke-FromNeutralDrive([string]$Script, [hashtable]$Bound) {
  if ($env:BATTLELAB_NEUTRAL_DRIVE) { return $false }
  $root = Split-Path (Split-Path $Script -Parent) -Parent
  if ($root.TrimEnd('\').Length -le 2) { return $false }
  # A letter already mapped to this folder is used again and the mapping is left in place afterwards: two builds
  # can run at once (parallel sessions), and unmapping under the other one would break it.
  $letter = $null
  & subst.exe | ForEach-Object { if ($_ -match '^([A-Z]):\\: => (.+)$' -and $Matches[2].TrimEnd('\') -eq $root.TrimEnd('\')) { $letter = $Matches[1] } }
  if (-not $letter) {
    $used = [IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 1).ToUpperInvariant() }
    $letter = 'B', 'Q', 'R', 'T', 'V', 'W', 'Y' | Where-Object { $used -notcontains $_ } | Select-Object -First 1
    if (-not $letter) { throw 'no spare drive letter (B, Q, R, T, V, W, Y) to build from: free one, then build again' }
    & subst.exe "${letter}:" $root
    if ($LASTEXITCODE) { throw "subst ${letter}: failed ($LASTEXITCODE)" }
  }
  # One build of a project at a time: two MSBuilds in the same folder crash each other (0xE0434352) and fight
  # over its .pdb files. A second caller of the same script waits here for the first to finish.
  $leaf = Split-Path $Script -Leaf
  $lock = [Threading.Mutex]::new($false, "BattleLab-$($leaf -replace '[^A-Za-z0-9]', '-')")
  $held = $false
  try { $held = $lock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held = $true }
  if (-not $held) {
    Write-Host "==> another $leaf is running: waiting for it to finish" -ForegroundColor Yellow
    try { $held = $lock.WaitOne([TimeSpan]::FromMinutes(45)) } catch [Threading.AbandonedMutexException] { $held = $true }
    if (-not $held) { $lock.Dispose(); throw "another $leaf has been running for 45 minutes: stop it, then build again" }
  }
  $env:BATTLELAB_NEUTRAL_DRIVE = $letter
  try {
    Write-Host "==> building from ${letter}:\ (so this PC's folder names stay out of the binaries)" -ForegroundColor Cyan
    $args2 = if ($Bound) { $Bound } else { @{} }
    # What it prints goes to the screen line by line: the caller calls us inside an `if (...)`, which would swallow it, the
    # compiler's errors included. Write-Host, not Out-Host: a caller can still catch it (*>&1).
    & (Join-Path "${letter}:\scripts" (Split-Path $Script -Leaf)) @args2 | ForEach-Object { Write-Host $_ }
  } finally {
    $env:BATTLELAB_NEUTRAL_DRIVE = $null
    $lock.ReleaseMutex(); $lock.Dispose()
  }
  return $true
}

# Output built before the drive mapping (or from another letter) still holds the old paths: an incremental build
# keeps them in Phobos.pdb and in every .obj it doesn't recompile. Clear-BuiltElsewhere removes such a build
# folder once, so the next build is a full one; Set-BuiltFrom marks a finished build with the letter it came from.
function Clear-BuiltElsewhere([string]$Dir) {
  if (-not $env:BATTLELAB_NEUTRAL_DRIVE -or -not (Test-Path $Dir)) { return $false }
  $mark = Join-Path $Dir '.built-from'
  if ((Test-Path $mark) -and (Get-Content -Raw $mark).Trim() -eq $env:BATTLELAB_NEUTRAL_DRIVE) { return $false }
  Write-Host "==> $Dir was built from another folder: clearing it for a full build" -ForegroundColor Cyan
  Remove-Item $Dir -Recurse -Force
  return $true
}
function Set-BuiltFrom([string]$Dir) {
  if ($env:BATTLELAB_NEUTRAL_DRIVE -and (Test-Path $Dir)) { [IO.File]::WriteAllText((Join-Path $Dir '.built-from'), $env:BATTLELAB_NEUTRAL_DRIVE) }
}
