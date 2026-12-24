# Follows one output file of real-input-run.ps1 until the app has ended.
param($name)
$d = $PSScriptRoot
$until = (Get-Date).AddSeconds(1260)
while (-not (Test-Path "$d\$name") -and -not (Test-Path "$d\done.txt") -and (Get-Date) -lt $until) { Start-Sleep -Milliseconds 100 }
if (-not (Test-Path "$d\$name")) { exit }
$file = [IO.File]::Open("$d\$name", 'Open', 'Read', 'ReadWrite')
$reader = New-Object IO.StreamReader($file)
$out = [Console]::Out
while ((Get-Date) -lt $until) {
    $done = Test-Path "$d\done.txt"
    $text = $reader.ReadToEnd()
    if ($text) { $out.Write($text.Replace("`r", '')); $out.Flush() }
    if ($done) { break }
    Start-Sleep -Milliseconds 100
}
$file.Close()
