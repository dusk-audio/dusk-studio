$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$name = 'sccache-v0.16.0-x86_64-pc-windows-msvc'
$exe = $env:DUSK_SCCACHE
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    $zip = Join-Path $env:TEMP "$name.zip"
    Invoke-WebRequest -UseBasicParsing -Uri "https://github.com/mozilla/sccache/releases/download/v0.16.0/$name.zip" -OutFile $zip
    if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne 'b8514ed7552e148b0a032114f745118dcb801791adafafeaf9935e4bfb0edf1b') {
        throw 'Unexpected sccache archive digest'
    }
    Expand-Archive -LiteralPath $zip -DestinationPath $env:TEMP -Force
    New-Item -ItemType Directory -Force -Path (Split-Path $exe) | Out-Null
    Copy-Item -LiteralPath "$env:TEMP\$name\sccache.exe" -Destination $exe
}
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne '9209ba7cc02278065b6795484228d8dda7125dd72f4a682a215fde0c195a4e0b') {
    throw 'Unexpected sccache executable digest'
}

# Let the OS reserve a private listener atomically for this build.
$env:SCCACHE_SERVER_PORT = '0'
$started = & $exe --start-server 2>&1 | Out-String
if ($LASTEXITCODE -ne 0 -or $started -notmatch 'Listening on address 127\.0\.0\.1:([1-9][0-9]*)\s*$') {
    throw "Unable to start a private sccache server: $started"
}
Set-Content -LiteralPath "$env:TEMP\sccache.port" -Value $Matches[1] -Encoding Ascii
