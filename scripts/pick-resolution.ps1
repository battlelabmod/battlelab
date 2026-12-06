# Picks the game resolution for a player's monitor on the first install (tracker sug-firstrun / review-hud option A).
# The HUD and menus are drawn at a fixed pixel size, so on big screens they get tiny. cnc-ddraw scales the game picture
# to the screen with integer_point (whole multiples stay sharp), so pick the largest whole divisor of the monitor that
# still gives at least 1080 lines: 4K -> 1920x1080 (2x), 1440p -> 2560x1440, 1080p -> 1920x1080, 5K -> 2560x1440,
# 3440x1440 -> 3440x1440, 5120x2160 -> 2560x1080. Smaller screens play at their own size.
# Refresh rate needs nothing: cnc-ddraw (maxfps=-1) presents at the monitor's own rate.
#
#   . scripts/pick-resolution.ps1; Get-MonitorSize; Select-GameResolution 3840 2160
#   pwsh scripts/pick-resolution.ps1 -SelfTest     # checks the table above (run-tests does this)
param([switch]$SelfTest)

function Select-GameResolution([int]$Width, [int]$Height) {
  $scale = [math]::Max(1, [math]::Floor($Height / 1080))
  # Whole divisors only, or the picture can't scale sharply.
  while ($scale -gt 1 -and (($Width % $scale) -or ($Height % $scale))) { $scale-- }
  $w = [int]($Width / $scale); $h = [int]($Height / $scale)
  if ($w -lt 800 -or $h -lt 600) { $w = 800; $h = 600 }
  [pscustomobject]@{ Width = $w; Height = $h; Scale = $scale }
}

# The primary monitor's real pixel size and refresh rate: its current video mode (EnumDisplaySettingsW), not the
# scaled desktop size Windows reports with display scaling on. Win32_VideoController is no good here: with two
# monitors it reported the secondary one.
function Get-MonitorSize {
  if (-not ('QoL.Display' -as [type])) {
    Add-Type -Namespace QoL -Name Display -MemberDefinition @'
[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct DEVMODEW {
  [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName;
  public ushort dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
  public uint dmFields;
  public int dmPositionX, dmPositionY;
  public uint dmDisplayOrientation, dmDisplayFixedOutput;
  public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
  [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName;
  public ushort dmLogPixels;
  public uint dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
  public uint dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
}
[DllImport("user32.dll", CharSet = CharSet.Unicode)]
static extern bool EnumDisplaySettingsW(string device, int mode, ref DEVMODEW dm);
// ENUM_CURRENT_SETTINGS of the primary display: { width, height, Hz }, or null.
public static int[] Current() {
  var dm = new DEVMODEW();
  dm.dmSize = (ushort)Marshal.SizeOf(typeof(DEVMODEW));
  if (!EnumDisplaySettingsW(null, -1, ref dm) || dm.dmPelsWidth == 0) return null;
  return new int[] { (int)dm.dmPelsWidth, (int)dm.dmPelsHeight, (int)dm.dmDisplayFrequency };
}
'@
  }
  $m = [QoL.Display]::Current()
  if (-not $m) { return $null }
  [pscustomobject]@{ Width = $m[0]; Height = $m[1]; Hz = $m[2] }
}

if ($SelfTest) {
  $cases = @(
    @(3840, 2160, 1920, 1080), @(2560, 1440, 2560, 1440), @(1920, 1080, 1920, 1080), @(5120, 2880, 2560, 1440),
    @(3440, 1440, 3440, 1440), @(5120, 2160, 2560, 1080), @(7680, 4320, 1920, 1080), @(1366, 768, 1366, 768),
    @(1920, 1200, 1920, 1200), @(2560, 1600, 2560, 1600), @(3840, 2400, 1920, 1200), @(1024, 576, 800, 600)
  )
  $bad = 0
  foreach ($c in $cases) {
    $r = Select-GameResolution $c[0] $c[1]
    $ok = $r.Width -eq $c[2] -and $r.Height -eq $c[3]
    if (-not $ok) { $bad++ }
    '{0} {1}x{2} -> {3}x{4} (want {5}x{6})' -f ($(if ($ok) { 'ok ' } else { 'BAD' })), $c[0], $c[1], $r.Width, $r.Height, $c[2], $c[3]
  }
  $m = Get-MonitorSize
  if ($m) { 'this monitor: {0}x{1} @ {2} Hz -> {3}' -f $m.Width, $m.Height, $m.Hz, ((Select-GameResolution $m.Width $m.Height) | ForEach-Object { "$($_.Width)x$($_.Height)" }) }
  exit $bad
}
