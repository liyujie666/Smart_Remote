param(
    [Parameter(Mandatory)][string]$BindAddress,
    [ValidateRange(1,65535)][int]$RelayPort = 45876,
    [switch]$Check,
    [switch]$Background
)

$ErrorActionPreference = 'Stop'
$server = Join-Path $PSScriptRoot 'SmartRemoteRelay.exe'
if (!(Test-Path -LiteralPath $server)) {
    $server = Join-Path $PSScriptRoot 'build\SmartRemoteRelay.exe'
}
if ([IPAddress]::Parse($BindAddress).AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
    throw 'An IPv4 address is required.'
}
$arguments = @('--hub','--register-local','--bind',$BindAddress,'--port',$RelayPort,'--signal-port','45875')
if ($Check) { $arguments += '--check' }
if ($Background -and !$Check) {
    $logs = Join-Path $env:LOCALAPPDATA 'SmartRemoteRelay\logs'
    New-Item -ItemType Directory -Path $logs -Force | Out-Null
    $log = Join-Path $logs ('hub-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    $proc = Start-Process -FilePath $server -WorkingDirectory (Split-Path -Parent $server) -ArgumentList $arguments `
        -WindowStyle Hidden -PassThru -RedirectStandardOutput "$log.log" -RedirectStandardError "$log.err"
    for ($i = 0; $i -lt 150; $i++) {
        if ($proc.HasExited) {
            Get-Content -LiteralPath "$log.err"
            throw "Hub startup failed. See $log.err"
        }
        if (Test-Path -LiteralPath "$log.log") {
            $lines = Get-Content -LiteralPath "$log.log"
            if ($lines -match '^[0-9a-f]{64}$') {
                Write-Host "Hub PID $($proc.Id). Log: $log.log"
                $lines
                return
            }
        }
        Start-Sleep -Milliseconds 100
    }
    throw "Hub PID $($proc.Id) did not report readiness. See $log.log and $log.err"
}
& $server @arguments
if ($LASTEXITCODE -ne 0) { throw "Smart Remote hub exited with code $LASTEXITCODE" }
