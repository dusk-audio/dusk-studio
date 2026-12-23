# Runs the app of real-input-app.sh in the desktop session with its output in files,
# puts text on that session's clipboard when the driver asks, and notes in windows.log
# the order of the app's windows, the foreground, the focus and the keys held: a press
# that does not take leaves no other trace of the window it reached.
$d = $PSScriptRoot
Get-Content "$d\env.txt" | ForEach-Object { $k, $v = $_ -split '=', 2; [Environment]::SetEnvironmentVariable($k, $v, 'Process') }
$exe = $env:DUSK_REAL_INPUT_EXE
Add-Type -TypeDefinition @"
using System; using System.Text; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class DuskWindows {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct GUI { public int size, flags; public IntPtr active, focus, capture, menu, move, caret; public RECT rc; }
  delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] static extern bool GetGUIThreadInfo(uint id, ref GUI g);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr h, uint cmd);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern short GetAsyncKeyState(int vk);
  [DllImport("user32.dll")] static extern bool OpenClipboard(IntPtr h);
  [DllImport("user32.dll")] static extern bool CloseClipboard();
  [DllImport("user32.dll")] static extern bool EmptyClipboard();
  [DllImport("user32.dll")] static extern IntPtr SetClipboardData(uint format, IntPtr data);
  [DllImport("user32.dll")] static extern IntPtr GetOpenClipboardWindow();
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr CreateWindowExW(int ex, string type, string name, int style, int x, int y, int w, int h, IntPtr parent, IntPtr menu, IntPtr instance, IntPtr data);
  [DllImport("user32.dll")] static extern bool DestroyWindow(IntPtr h);
  // Both return what stands in the way, or an empty text.
  public static string ClipboardHolder() {
    if (!OpenClipboard(IntPtr.Zero)) return "held by " + Name(GetOpenClipboardWindow());
    CloseClipboard(); return ""; }
  public static string PutClipboard(string text) {
    var owner = CreateWindowExW(0, "STATIC", "", 0, 0, 0, 0, 0, new IntPtr(-3), IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
    try {
      if (!OpenClipboard(owner)) return "held by " + Name(GetOpenClipboardWindow());
      try {
        if (!EmptyClipboard()) return "not emptied";
        if (text.Length > 0 && SetClipboardData(13, Marshal.StringToHGlobalUni(text)) == IntPtr.Zero) return "refused the text";
        return ""; }
      finally { CloseClipboard(); } }
    finally { DestroyWindow(owner); } }
  static string Name(IntPtr h) {
    if (h == IntPtr.Zero) return "none";
    var s = new StringBuilder(200); GetClassNameW(h, s, 200); uint pid; GetWindowThreadProcessId(h, out pid);
    return h.ToInt64().ToString("x") + " " + s + " pid " + pid; }
  static List<IntPtr> Tops(uint pid) {
    var found = new List<IntPtr>();
    EnumWindows((h, p) => { uint id; GetWindowThreadProcessId(h, out id); if (id == pid && IsWindowVisible(h)) found.Add(h); return true; }, IntPtr.Zero);
    return found; }
  static void Tree(IntPtr h, int depth, StringBuilder o) {
    for (var c = GetWindow(h, 5); c != IntPtr.Zero; c = GetWindow(c, 2)) {
      RECT r; GetWindowRect(c, out r); var s = new StringBuilder(200); GetClassNameW(c, s, 200);
      o.AppendFormat("\n{0}{1:x} {2} {3},{4} {5}x{6}{7}", new string(' ', 4 + depth * 2), c.ToInt64(), s, r.L, r.T, r.R - r.L, r.B - r.T, IsWindowVisible(c) ? "" : " hidden");
      Tree(c, depth + 1, o); } }
  static string State(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0 ? "down" : "up"; }
  public static string Focus(uint pid) {
    var o = new StringBuilder("foreground " + Name(GetForegroundWindow()));
    var tops = Tops(pid);
    if (tops.Count > 0) { uint p; var t = GetWindowThreadProcessId(tops[0], out p); var g = new GUI(); g.size = Marshal.SizeOf(typeof(GUI));
      if (GetGUIThreadInfo(t, ref g)) o.Append(" | active " + Name(g.active) + " | focus " + Name(g.focus) + " | capture " + Name(g.capture)); }
    o.Append(" | space " + State(0x20) + " alt " + State(0x12) + " ctrl " + State(0x11) + " shift " + State(0x10) + " left " + State(1));
    return o.ToString(); }
  public static string Stack(uint pid) {
    var o = new StringBuilder("children, topmost first");
    foreach (var t in Tops(pid)) { RECT r; GetWindowRect(t, out r); o.AppendFormat("\n  {0} {1},{2} {3}x{4}", Name(t), r.L, r.T, r.R - r.L, r.B - r.T); Tree(t, 0, o); }
    return o.ToString(); }
}
"@
$clips = 0
$ended = 'failed'
function Note($text) { $w.WriteLine("$((Get-Date).ToString('HH:mm:ss.fff')) $text") }
# Reading the clipboard can wait on the program that owns it, so its old content is
# not kept: this is the test guest.
function Put($text) {
    for ($i = 0; $i -lt 100; $i++) {
        $why = [DuskWindows]::PutClipboard($text)
        if (-not $why) { return $true }
        Note "clipboard $why"
        Start-Sleep -Milliseconds 50
    }
    return $false
}
try {
    $w = New-Object IO.StreamWriter("$d\windows.log", $false)
    $w.AutoFlush = $true
    $p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -RedirectStandardOutput "$d\stdout.log" -RedirectStandardError "$d\stderr.log" -PassThru
    # Without the handle in hand the exit code is gone with the process.
    $null = $p.Handle
    Set-Content "$d\pid.txt" $p.Id
    $until = (Get-Date).AddSeconds(1200); $focus = ''; $stack = ''; $turn = 0
    while (-not $p.HasExited -and (Get-Date) -lt $until) {
        $ask = "$d\clip-$($clips + 1).txt"
        if (Test-Path $ask) {
            $clips++
            if (Put ([IO.File]::ReadAllText($ask))) {
                # Other programs read the clipboard as soon as it changes, and the app
                # cannot paste while one of them has it open.
                $free = 0
                for ($i = 0; $i -lt 150 -and $free -lt 15; $i++) {
                    $why = [DuskWindows]::ClipboardHolder()
                    if ($why) { $free = 0; Note "clipboard $why" } else { $free++ }
                    Start-Sleep -Milliseconds 20
                }
                Rename-Item $ask "clip-$clips.done"
            }
        }
        $f = [DuskWindows]::Focus($p.Id)
        if ($f -ne $focus) { $focus = $f; Note $f }
        if ($turn++ % 5 -eq 0) { $s = [DuskWindows]::Stack($p.Id); if ($s -ne $stack) { $stack = $s; Note $s } }
        Start-Sleep -Milliseconds 20
    }
    if ($p.HasExited) { $ended = $p.ExitCode } else { $ended = 'failed: still running after 20 minutes' }
} catch { $ended = "failed: $_" }
finally {
    if ($p -and -not $p.HasExited) { $p.Kill(); $p.WaitForExit() }
    if ($clips -gt 0) { $null = Put '' }
    if ($w) { $w.Close() }
    Set-Content "$d\exit.txt" $ended
    Set-Content "$d\done.txt" 'done'
}
