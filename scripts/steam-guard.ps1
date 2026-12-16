# Dot-sourced by setup.ps1 and skirmish.ps1: the Steam install is only ever read (CLAUDE.md), so a -DevDir that
# is the Steam folder, or sits inside it (or holds it), is refused before anything is copied there.
# The -Install check refuses a game folder inside the install folder.

# The folder's full path without a trailing backslash. Every junction or link on the way is followed, in a parent
# folder as well as the folder itself; the part of the path that doesn't exist yet is kept as written.
function Get-RealFolder([string]$Path, [int]$Depth = 0) {
  $full = [IO.Path]::GetFullPath($Path).TrimEnd('\')
  if ($Depth -gt 16) { return $full }   # a loop of links: give up following
  $root = [IO.Path]::GetPathRoot($full)
  $real = $root.TrimEnd('\')
  foreach ($seg in $full.Substring($root.Length).Split('\', [StringSplitOptions]::RemoveEmptyEntries)) {
    $p = "$real\$seg"
    $it = Get-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue
    if ($it -and $it.LinkTarget) {
      $t = $it.ResolveLinkTarget($true)
      # The target's own parents can be links too.
      if ($t) { $p = Get-RealFolder $t.FullName ($Depth + 1) }
    }
    $real = $p
  }
  if (-not $real) { $real = $full }
  $real
}

# Throws when the two folders are the same or one is inside the other (case-insensitive, trailing \ ignored).
function Assert-SeparateFromSteam([string]$SteamDir, [string]$DevDir) {
  $s, $d = (Get-RealFolder $SteamDir), (Get-RealFolder $DevDir)
  if ($s -ieq $d -or $d.StartsWith("$s\", 'OrdinalIgnoreCase') -or $s.StartsWith("$d\", 'OrdinalIgnoreCase')) {
    throw "DevDir and SteamDir must be separate folders (neither inside the other): $DevDir"
  }
}
