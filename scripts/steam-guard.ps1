# Dot-sourced by setup.ps1 and skirmish.ps1: the Steam install is only ever read (CLAUDE.md), so a -DevDir that
# is the Steam folder, or sits inside it (or holds it), is refused before anything is copied there.
# Board bug-setup-apply-no-steam-guard; the -Install check came from bug-install-game-folder-inside-dest.

# The folder's full path without a trailing backslash; a junction or link is followed where the folder exists.
function Get-RealFolder([string]$Path) {
  $full = [IO.Path]::GetFullPath($Path).TrimEnd('\')
  $it = Get-Item -LiteralPath $full -ErrorAction SilentlyContinue
  if ($it -and $it.LinkTarget) { $t = $it.ResolveLinkTarget($true); if ($t) { $full = $t.FullName.TrimEnd('\') } }
  $full
}

# Throws when the two folders are the same or one is inside the other (case-insensitive, trailing \ ignored).
function Assert-SeparateFromSteam([string]$SteamDir, [string]$DevDir) {
  $s, $d = (Get-RealFolder $SteamDir), (Get-RealFolder $DevDir)
  if ($s -ieq $d -or $d.StartsWith("$s\", 'OrdinalIgnoreCase') -or $s.StartsWith("$d\", 'OrdinalIgnoreCase')) {
    throw "DevDir and SteamDir must be separate folders (neither inside the other): $DevDir"
  }
}
