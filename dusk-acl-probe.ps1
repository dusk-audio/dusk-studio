$ErrorActionPreference = 'Continue'
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class AclProbe {
  [StructLayout(LayoutKind.Sequential)] struct SA { public int n; public IntPtr sd; public int inherit; }
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool ConvertStringSecurityDescriptorToSecurityDescriptorW(string s, uint rev, out IntPtr sd, IntPtr size);
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool ConvertSecurityDescriptorToStringSecurityDescriptorW(IntPtr sd, uint rev, uint info, out IntPtr s, IntPtr size);
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode)] static extern uint GetNamedSecurityInfoW(string path, int type, uint info, out IntPtr owner, out IntPtr group, out IntPtr dacl, out IntPtr sacl, out IntPtr sd);
  [DllImport("advapi32.dll", CharSet=CharSet.Unicode)] static extern uint SetNamedSecurityInfoW(string path, int type, uint info, IntPtr owner, IntPtr group, IntPtr dacl, IntPtr sacl);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr CreateFileW(string path, uint access, uint share, ref SA sa, uint mode, uint flags, IntPtr t);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  const uint Fields = 1 | 2 | 4 | 0x10;
  public static string Show(string path) {
    IntPtr o, g, d, l, sd, s; uint rc = GetNamedSecurityInfoW(path, 1, Fields, out o, out g, out d, out l, out sd);
    if (rc != 0) return "read failed " + rc;
    ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, 1, Fields, out s, IntPtr.Zero); return Marshal.PtrToStringUni(s); }
  public static string Create(string path) {
    IntPtr sd; ConvertStringSecurityDescriptorToSecurityDescriptorW("D:P(A;;FA;;;OW)(A;;FA;;;SY)", 1, out sd, IntPtr.Zero);
    var sa = new SA(); sa.n = Marshal.SizeOf(typeof(SA)); sa.sd = sd;
    var h = CreateFileW(path, 0x40000000, 0, ref sa, 1, 0x80, IntPtr.Zero); if (h == new IntPtr(-1)) return "create failed " + Marshal.GetLastWin32Error();
    CloseHandle(h); return "created"; }
  public static string Copy(string from, string to) {
    IntPtr o, g, d, l, sd; uint rc = GetNamedSecurityInfoW(from, 1, Fields, out o, out g, out d, out l, out sd); if (rc != 0) return "read failed " + rc;
    return "dacl " + SetNamedSecurityInfoW(to, 1, 4 | 0x20000000, IntPtr.Zero, IntPtr.Zero, d, IntPtr.Zero); }
}
"@
"temp $env:TEMP, user $(whoami)"
foreach ($base in @($env:TEMP, $env:RUNNER_TEMP) | Where-Object { $_ }) {
    "== $base"
    "folder   " + [AclProbe]::Show($base)
    $d = Join-Path $base ('dusk-acl-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    $null = New-Item -ItemType Directory "$d\Mix\.dusk-render-1"
    [IO.File]::WriteAllText("$d\Mix\mixdown.wav", 'x')
    $staged = "$d\Mix\.dusk-render-1\mixdown.wav"
    "existing " + [AclProbe]::Show("$d\Mix\mixdown.wav")
    [AclProbe]::Create($staged)
    "private  " + [AclProbe]::Show($staged)
    [AclProbe]::Copy("$d\Mix\mixdown.wav", $staged)
    "applied  " + [AclProbe]::Show($staged)
    Remove-Item -Recurse -Force $d
}
