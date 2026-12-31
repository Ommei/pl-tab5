# 起動中の pl_sim のウィンドウ内の位置をクリックする（確認用）。クリック後、マウスの位置は元に戻す。
param([int]$X, [int]$Y)
Add-Type @"
using System; using System.Runtime.InteropServices;
public class M { [StructLayout(LayoutKind.Sequential)] public struct P { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref P p);
  [DllImport("user32.dll")] public static extern bool GetCursorPos(out P p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, UIntPtr e); }
"@
[M]::SetProcessDPIAware() | Out-Null
$p = Get-Process pl_sim -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $p) { "ウィンドウが見つかりません"; exit 1 }
[M]::SetForegroundWindow($p.MainWindowHandle) | Out-Null; Start-Sleep -Milliseconds 300
$old = New-Object M+P; [M]::GetCursorPos([ref]$old) | Out-Null
$pt = New-Object M+P; $pt.X = $X; $pt.Y = $Y; [M]::ClientToScreen($p.MainWindowHandle, [ref]$pt) | Out-Null
[M]::SetCursorPos($pt.X, $pt.Y) | Out-Null; Start-Sleep -Milliseconds 150
[M]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 120
[M]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 400
[M]::SetCursorPos($old.X, $old.Y) | Out-Null
