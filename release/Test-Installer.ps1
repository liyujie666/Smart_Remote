param([Parameter(Mandatory)][string]$OutputDir, [string]$Reference = "$PSScriptRoot\..\build\SmartRemote.exe")
$ErrorActionPreference = 'Stop'
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path
$root = Join-Path $PSScriptRoot ("..\build\installer-test-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$target = (New-Item -ItemType Directory -Path $root).FullName
$setup = Join-Path $OutputDir 'SmartRemote-Setup-x64.exe'
$patch = Join-Path $OutputDir 'SmartRemote-Update-x64.exe'
$client = Join-Path $target 'app\SmartRemote.exe'
$agent = Join-Path $target 'app\SmartRemoteDesktopAgent.exe'
$agentReference = Join-Path (Split-Path -Parent $Reference) 'SmartRemoteDesktopAgent.exe'
$id = Join-Path $target 'app\runtime.id'
$oldEnv = @{}
function Invoke-RemoteStage([string]$Program, [bool]$Success, [switch]$Resume) {
    $flags = if ($Resume) { '/S /STAGEONLY /RESUME' } else { '/S /STAGEONLY' }
    $process = Start-Process -FilePath $Program -ArgumentList "$flags /D=$target" -WindowStyle Hidden -Wait -PassThru
    if (($process.ExitCode -eq 0) -ne $Success) { throw "$Program returned $($process.ExitCode), expected success: $Success" }
}
try {
    foreach ($key in @('PATH','QT_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_QPA_PLATFORM','QT_QUICK_BACKEND')) {
        $oldEnv[$key] = [Environment]::GetEnvironmentVariable($key)
        [Environment]::SetEnvironmentVariable($key, $null)
    }
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    Invoke-RemoteStage $patch $false
    if (Test-Path -LiteralPath $client) { throw 'Patch must not install on an empty target' }
    Invoke-RemoteStage $setup $true
    if (!(Test-Path -LiteralPath $client)) { throw 'The installed client is missing' }
    $expected = (Get-FileHash -LiteralPath $Reference).Hash
    if ((Get-FileHash -LiteralPath $client).Hash -ne $expected) { throw 'Installer content mismatch' }
    $expectedAgent = (Get-FileHash -LiteralPath $agentReference).Hash
    if ((Get-FileHash -LiteralPath $agent).Hash -ne $expectedAgent) { throw 'Desktop agent content mismatch' }
    $icon = Join-Path $target 'app\SmartRemote-pair.ico'
    if ((Get-FileHash -LiteralPath $icon).Hash -ne (Get-FileHash -LiteralPath "$PSScriptRoot\..\src\remote.ico").Hash) {
        throw 'Shortcut icon differs from the application resource'
    }
    if (Get-ChildItem -LiteralPath $target -File -Recurse | Where-Object {
        $_.Name -match 'SmartRemoteRelay|SmartRemoteConsole|Start-Campus|\.dpapi$|\.pem$|\.dat$|accounts\.(json|sqlite3)|\.pfx$|\.ps1$|qsqlite\.dll|Qt6Sql\.dll'
    }) { throw 'Unexpected server, script or credential file in client installer' }
    $runtime = [IO.File]::ReadAllText($id)
    [IO.File]::WriteAllText($id, 'incompatible')
    Invoke-RemoteStage $patch $false
    if ((Get-FileHash -LiteralPath $client).Hash -ne $expected) { throw 'Incompatible update replaced client' }
    [IO.File]::WriteAllText($id, $runtime)
    # An EXE-only patch cannot repair an incomplete runtime.
    $heldAgent = Rename-Item -LiteralPath $agent -NewName 'agent-test.hold' -PassThru
    try { Invoke-RemoteStage $patch $false } finally {
        Rename-Item -LiteralPath $heldAgent.FullName -NewName 'SmartRemoteDesktopAgent.exe'
    }
    # Damaged staged file proves the patch really replaces it. Never modify a user's installed copy.
    [IO.File]::WriteAllText($client, 'isolated test copy')
    Invoke-RemoteStage $patch $true
    if ((Get-FileHash -LiteralPath $client).Hash -ne $expected) { throw 'Patch did not restore client' }
    if ((Get-FileHash -LiteralPath $agent).Hash -ne $expectedAgent) { throw 'Patch altered desktop agent' }
    # Match a second tray instance. The old image must stay readable while
    # the installed name switches. A genuine rename denial must roll back.
    $marker = [System.Threading.Mutex]::new($false, 'Local\SmartRemote.StageClient.69D57CD1')
    try {
        [IO.File]::WriteAllText($client, 'previous image')
        $locked = [IO.File]::Open($client, 'Open', 'Read', 'Read')
        try { Invoke-RemoteStage $patch $false -Resume } finally { $locked.Dispose() }
        if ([IO.File]::ReadAllText($client) -cne 'previous image') { throw 'Locked client was changed' }
        $old = [IO.File]::Open($client, 'Open', 'Read', [IO.FileShare]::Read -bor [IO.FileShare]::Delete)
        try {
            Invoke-RemoteStage $patch $true -Resume
            if ($old.ReadByte() -ne [byte][char]'p' -or (Get-FileHash -LiteralPath $client).Hash -ne $expected) {
                throw 'Resumed patch failed with an extra client'
            }
        } finally { $old.Dispose() }
        Invoke-RemoteStage $setup $false -Resume
        if ((Get-FileHash -LiteralPath $client).Hash -ne $expected) { throw 'Busy setup damaged client' }
    } finally { $marker.Dispose() }
    Invoke-RemoteStage $setup $true -Resume
    & $client --self-test | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Installed self-test failed: $LASTEXITCODE" }
    Write-Host "Verified isolated setup, repair, patch, resume with extra client, locked EXE and runtime rejection: $target"
} finally {
    foreach ($key in $oldEnv.Keys) { [Environment]::SetEnvironmentVariable($key, $oldEnv[$key]) }
}
