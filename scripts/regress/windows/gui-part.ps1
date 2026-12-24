# One part of the window suite against a built app on this machine, in the
# desktop session it is called from:
#   gui-part.ps1 -App <exe> -Fixtures <roots> -Part 2/6 -Out <folder>
# With "engine" for the part it runs the two self-tests and the scenarios that
# need no window instead.
# gui_parts.py deals the suite and starts each app instance through this script,
# with the app and the fixture roots in the environment:
#   gui-part.ps1 -Launch <spec file> <log file> <seconds>
[CmdletBinding(PositionalBinding = $false)]
param([string]$App, [string]$Fixtures, [string]$Part, [string]$Out, [switch]$Launch,
      [Parameter(ValueFromRemainingArguments)][string[]]$Rest)

. (Join-Path $PSScriptRoot 'source/inline-lib.ps1')
. (Join-Path $PSScriptRoot 'lib.ps1')
$ErrorActionPreference = 'Stop'

# The package run reports to a server on the host that drives the guest.
function Invoke-RegressPost($text, $path) { Write-Host $text }

if ($Launch) {
    $spec = [IO.File]::ReadAllText($Rest[0])
    $log = $Rest[1]
    $rgExe = $env:DUSK_REGRESS_APP
    $rgRoot = Join-Path ([IO.Path]::GetTempPath()) ('dusk-gui-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    [void][IO.Directory]::CreateDirectory($rgRoot)
    $code = 1
    try {
        Stop-RegressApps
        $envs = New-RegressSandbox 'gui'
        $envs['DUSKSTUDIO_FIXTURE_DIR'] = $env:DUSK_REGRESS_FIXTURE_ROOTS
        if ($spec -cmatch '^DUSKSTUDIO_RUN_[A-Z_]*SELFTEST$') { $envs[$spec] = '1' }
        else { $envs['DUSKSTUDIO_RUN_SCENARIOS'] = $spec }
        if ($spec.StartsWith('gui:')) {
            $envs['DUSKSTUDIO_SETTINGS_SCAN_TEST'] = '1'
            Initialize-RegressPickerCache $envs['DUSKSTUDIO_CONFIG_DIR'] @($env:DUSK_REGRESS_FIXTURE_ROOTS -split ';' | Where-Object { $_ })
        }
        $code = Invoke-RegressApp 'gui' $envs '' ([int]$Rest[2])
        Copy-Item -LiteralPath (Join-Path $rgRoot 'gui.log') -Destination $log -Force
        if ([string]$code -ceq 'TIMEOUT') { $code = 124 }
    } finally {
        [void](Remove-RegressTree $rgRoot)
    }
    exit $code
}

# The hosted runners start at 1024x768, smaller than the app's own minimum window.
function Set-ScreenSize([int]$width, [int]$height) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class DuskScreen {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DevMode {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        public ushort SpecVersion, DriverVersion, Size, DriverExtra;
        public uint Fields;
        public int PositionX, PositionY;
        public uint DisplayOrientation, DisplayFixedOutput;
        public short Color, Duplex, YResolution, TTOption, Collate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string FormName;
        public ushort LogPixels;
        public uint BitsPerPel, PelsWidth, PelsHeight, DisplayFlags, DisplayFrequency;
        public uint ICMMethod, ICMIntent, MediaType, DitherType, Reserved1, Reserved2, PanningWidth, PanningHeight;
    }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern bool EnumDisplaySettingsW(string device, int mode, ref DevMode settings);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int ChangeDisplaySettingsW(ref DevMode settings, int flags);
    public static string Set(int width, int height) {
        var mode = new DevMode();
        mode.Size = (ushort)Marshal.SizeOf(typeof(DevMode));
        if (!EnumDisplaySettingsW(null, -1, ref mode)) return "the display settings cannot be read";
        if (mode.PelsWidth >= width && mode.PelsHeight >= height)
            return "the screen is " + mode.PelsWidth + "x" + mode.PelsHeight;
        mode.PelsWidth = (uint)width;
        mode.PelsHeight = (uint)height;
        mode.Fields = 0x80000 | 0x100000;
        return "screen set to " + width + "x" + height + ": " + ChangeDisplaySettingsW(ref mode, 0);
    }
}
'@
    Write-Host ([DuskScreen]::Set($width, $height))
}

if (-not (Test-Path -LiteralPath $App -PathType Leaf)) { throw "no app at $App" }
[void][IO.Directory]::CreateDirectory($Out)
$Out = (Resolve-Path -LiteralPath $Out).Path
$env:DUSK_REGRESS_APP = (Resolve-Path -LiteralPath $App).Path
$env:DUSK_REGRESS_FIXTURE_ROOTS = (@($Fixtures -split ';' | ForEach-Object { (Resolve-Path -LiteralPath $_).Path }) -join ';')
Set-ScreenSize 1920 1080

$launcher = @('powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-Launch')
$list = Join-Path $Out 'list'
[IO.File]::WriteAllText("$list.spec", 'list')
& $launcher[0] $launcher[1..6] "$list.spec" $list 60
if ($LASTEXITCODE -ne 0) { Get-Content -LiteralPath $list; throw "the app listed no scenarios (exit $LASTEXITCODE)" }
$budget = if ($env:DUSK_REGRESS_GUI_BUDGET) { $env:DUSK_REGRESS_GUI_BUDGET } else { 900 }
$selection = '--part', $Part, '--skips', 'windows'
if ($Part -ceq 'engine') {
    $selection = '--suite', 'engine', '--skips', 'windows-engine'
    foreach ($test in 'DUSKSTUDIO_RUN_SELFTEST', 'DUSKSTUDIO_RUN_IPC_SELFTEST') {
        $log = Join-Path $Out "$test.log"
        [IO.File]::WriteAllText("$log.spec", $test)
        & $launcher[0] $launcher[1..6] "$log.spec" $log 300
        $code = $LASTEXITCODE
        Get-Content -LiteralPath $log -Encoding UTF8
        if ($code -ne 0) { throw "$test ended with exit $code" }
    }
}
& python (Join-Path $PSScriptRoot '../gui_parts.py') run --list $list `
    --times (Join-Path $PSScriptRoot '../../../tools/gui-case-times.tsv') `
    $selection --budget $budget --rerun-failed --out $Out '--' $launcher
$code = $LASTEXITCODE
if (Test-Path -LiteralPath "$Out\all.log") { Get-Content -LiteralPath "$Out\all.log" -Encoding UTF8 }
exit $code
