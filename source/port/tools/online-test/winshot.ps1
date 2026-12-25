# winshot.ps1 EXE INDEX PNG: a picture of one test copy's game window only (nothing else on the screen).
# INDEX 0 is the copy started first (A), 1 the second (B). The window draws itself into the picture (PrintWindow with
# PW_RENDERFULLCONTENT), so it works with the window behind others and nothing is brought to the front.
param([string]$Exe, [int]$Index, [string]$Png)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class WinShot {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[WinShot]::SetProcessDPIAware() | Out-Null
$p = @(Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($Exe)) -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Exe } | Sort-Object StartTime)
if ($p.Count -le $Index -or $p[$Index].MainWindowHandle -eq 0) { Write-Output "no window for copy $Index"; exit 1 }
$h = $p[$Index].MainWindowHandle
$r = New-Object WinShot+RECT
[WinShot]::GetWindowRect($h, [ref]$r) | Out-Null
$w = $r.Right - $r.Left; $hgt = $r.Bottom - $r.Top
$bmp = New-Object System.Drawing.Bitmap $w, $hgt
$g = [System.Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
$ok = [WinShot]::PrintWindow($h, $dc, 2)
$g.ReleaseHdc($dc)
$bmp.Save($Png)
Write-Output "saved $Png ($w x $hgt, PrintWindow $ok, pid $($p[$Index].Id))"
