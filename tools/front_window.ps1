# Bring a game window to the front by its title tag ([HOST] / [GUEST]) -- for
# tests of how the game treats input while its window is or is not focused.
param([string]$Tag = 'GUEST')
Add-Type @'
using System; using System.Runtime.InteropServices; using System.Text;
public class FW { public delegate bool EP(IntPtr h, IntPtr l);
[DllImport("user32.dll")] public static extern bool EnumWindows(EP f, IntPtr l);
[DllImport("user32.dll")] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow(); }
'@
$script:hit = [IntPtr]::Zero
[FW]::EnumWindows({ param($h, $l)
    $sb = New-Object Text.StringBuilder 256
    [void][FW]::GetWindowText($h, $sb, 256)
    if ($sb.ToString() -like "``[$Tag``]*") { $script:hit = $h }
    $true }, [IntPtr]::Zero) | Out-Null
if ($script:hit -eq [IntPtr]::Zero) { "no [$Tag] window"; exit 1 }
[FW]::SetForegroundWindow($script:hit) | Out-Null
$sb2 = New-Object Text.StringBuilder 256
[void][FW]::GetWindowText([FW]::GetForegroundWindow(), $sb2, 256)
"foreground now: $($sb2.ToString())"
