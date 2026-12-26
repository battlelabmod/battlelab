# Copy-WhenFree SOURCE DESTINATION: copies one file into the game folder (dot-source this file).
# A file that is already the same is left alone, so a game or a virus scan that still holds it doesn't matter. Otherwise
# it tries again for a few seconds, then stops with the file's name.
function Test-SameFile([string]$A, [string]$B) {
  if (-not (Test-Path -LiteralPath $B)) { return $false }
  if ((Get-Item -LiteralPath $A).Length -ne (Get-Item -LiteralPath $B).Length) { return $false }
  (Get-FileHash -LiteralPath $A -ErrorAction Stop).Hash -eq (Get-FileHash -LiteralPath $B -ErrorAction Stop).Hash
}

function Copy-WhenFree([string]$Source, [string]$Destination, [double]$WaitSeconds = 8) {
  if (-not (Test-Path -LiteralPath $Source)) { throw "$Source is not there" }
  if (Test-Path -LiteralPath $Destination -PathType Container) { $Destination = Join-Path $Destination (Split-Path $Source -Leaf) }
  $clock = [Diagnostics.Stopwatch]::StartNew()
  while ($true) {
    try {
      if (-not (Test-SameFile $Source $Destination)) { Copy-Item -LiteralPath $Source -Destination $Destination -Force -ErrorAction Stop }
      return
    } catch {
      # Only a file in use is worth waiting for; a full disk or a missing folder is not.
      $e = $_.Exception
      while ($e -and $e -isnot [IO.IOException] -and $e -isnot [UnauthorizedAccessException]) { $e = $e.InnerException }
      if (-not $e -or $e -is [IO.DirectoryNotFoundException]) { throw }
      if ($clock.Elapsed.TotalSeconds -ge $WaitSeconds) {
        throw "$Destination could not be replaced for $WaitSeconds s (still in use by another program?): $($e.Message)"
      }
    }
    Start-Sleep -Milliseconds 250
  }
}
