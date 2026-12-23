# Gives a machine without a sound card one: Scream 4.0, an open source virtual
# driver (Microsoft Public License). GitHub's Windows machines have none, and the
# window suite plays and records. Never run on a machine that has a sound card.
param([Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

if (Get-CimInstance Win32_SoundDevice) { 'this machine has a sound card already'; exit 0 }

$url = 'https://github.com/duncanthrax/scream/releases/download/4.0/Scream4.0.zip'
$sum = 'fa33e25f9a46c61e4e0cd83362c51c3d2a45c6fe4091aad7507e240e40f1a520'
$zip = Join-Path $Work 'scream.zip'
$folder = Join-Path $Work 'scream'
foreach ($try in 1..4) {
    try { Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing; break }
    catch { if ($try -eq 4) { throw }; Start-Sleep (5 * $try) }
}
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $sum) { throw "$url is not the driver this script was written for" }
Expand-Archive -LiteralPath $zip -DestinationPath $folder -Force
$driver = Join-Path $folder 'Install\driver\x64'

# Windows stops to ask about a publisher it does not trust yet.
$publisher = (Get-AuthenticodeSignature "$driver\Scream.sys").SignerCertificate
$store = New-Object System.Security.Cryptography.X509Certificates.X509Store('TrustedPublisher', 'LocalMachine')
$store.Open('ReadWrite')
$store.Add($publisher)
$store.Close()

& (Join-Path $folder 'Install\helpers\devcon-x64.exe') install "$driver\Scream.inf" '*Scream'
if ($LASTEXITCODE -ne 0) { throw "the driver was not installed (devcon ended with $LASTEXITCODE)" }
Restart-Service AudioEndpointBuilder -Force
Start-Service Audiosrv
foreach ($i in 1..30) {
    $card = Get-CimInstance Win32_SoundDevice | Where-Object { $_.Status -eq 'OK' }
    $outputs = Get-PnpDevice -Class AudioEndpoint -Status OK -ErrorAction SilentlyContinue
    if ($card -and $outputs) { break }
    Start-Sleep 1
}
if (-not $card -or -not $outputs) { throw 'the driver is installed, but Windows shows no sound device' }
$card | ForEach-Object { "sound card: $($_.Name)" }
$outputs | ForEach-Object { "endpoint:   $($_.FriendlyName)" }
