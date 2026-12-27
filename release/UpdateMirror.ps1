# Publish only update files. No drafts, keys or build metadata are served.
$mirrorSshOptions = @('-o','BatchMode=yes','-o','ConnectTimeout=12','-o','StrictHostKeyChecking=yes',
    '-o','UpdateHostKeys=no','-o','ClearAllForwardings=yes','-o','ServerAliveInterval=15','-o','ServerAliveCountMax=3')
$mirrorRoot = '/srv/smartremote-updates'
$mirrorTool = '/opt/smartremote-updates/store.py'
$mirrorBase = 'https://47.93.200.196/smartremote/releases'

function Assert-MirrorAsset([string]$Relative, [string]$Hash) {
    $temp = [IO.Path]::GetTempFileName()
    try {
        # No redirects or certificate overrides. Verify what a client actually receives.
        & curl.exe -fsS --max-time 300 --connect-timeout 12 --proto '=https' --output $temp "$mirrorBase/$Relative"
        if ($LASTEXITCODE -or (Get-UpdateHash $temp) -cne $Hash) {
            throw "HTTPS mirror check failed for $Relative. Retry with the same build."
        }
    } finally { [IO.File]::Delete($temp) }
}

function Assert-MirrorAdvance([string]$Dir, [string]$Name) {
    # Fail before publishing on GitHub if this build cannot advance the live channel.
    # The server checks once more under its activation lock.
    $temp = [IO.Path]::GetTempFileName()
    try {
        $status = & curl.exe -sS --max-time 30 --max-filesize 32768 --proto '=https' --write-out '%{http_code}' --output $temp "$mirrorBase/latest/download/$Name"
        if ($LASTEXITCODE) { throw 'Cannot verify current primary version.' }
        if ($status -eq '404') { return } # First release on an empty server.
        if ($status -ne '200') { throw "Unexpected primary HTTP status $status." }
        if ((Get-UpdateHash $temp) -ceq (Get-UpdateHash "$Dir\$Name")) { return }
        $current = Get-VerifiedManifest $temp
        $next = Get-VerifiedManifest "$Dir\$Name"
        if ($current.format -cne $next.format) { throw 'Wrong channel on primary.' }
        if ($Name -ceq 'SmartRemote-Android.json') {
            if ([int]$next.versionCode -le [int]$current.versionCode) { throw 'Increase Android versionCode.' }
        } elseif ([version]$next.version -le [version]$current.version) { throw 'Increase Windows version.' }
    } finally { [IO.File]::Delete($temp) }
}

function Start-UpdateStage([string]$Dir, [string]$Tag, [string]$SshHost) {
    if ($SshHost -cnotmatch '^[A-Za-z0-9][A-Za-z0-9_.-]*$') { throw 'Use a trusted SSH host alias.' }
    $inventory = Get-UpdateInventory $Dir $Tag
    $manifest = if ($Tag.StartsWith('android-')) { 'SmartRemote-Android.json' } else { 'SmartRemote-Windows-x64.json' }
    Assert-MirrorAdvance $Dir $manifest
    $tmp = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($tmp) | Out-Null
    $path = Join-Path $tmp 'inventory.json'
    try {
        [IO.File]::WriteAllText($path, ($inventory | ConvertTo-Json -Compress), [Text.Encoding]::ASCII)
        $hash = Get-UpdateHash $path
        $incoming = "$mirrorRoot/incoming/$hash"
        $helperHash = Get-UpdateHash "$PSScriptRoot\..\deploy\updates\store.py"
        $check = "set -e; echo '$helperHash  $mirrorTool' | sha256sum -c -; systemctl is-active --quiet smartremote-updates"
        $check += "; test -O $mirrorRoot; umask 077; mkdir -p $incoming; test ! -L $incoming"
        & ssh.exe @mirrorSshOptions -T $SshHost $check | Out-Host
        if ($LASTEXITCODE) { throw 'Update mirror unavailable or store.py differs. Check deployment and SSH.' }
        $paths = @($path) + @($inventory.files.Keys | ForEach-Object { Join-Path $Dir $_ })
        & scp.exe @mirrorSshOptions @paths "$($SshHost):$incoming/" | Out-Host
        if ($LASTEXITCODE) { throw 'Update mirror upload failed. No latest change.' }
    } finally {
        [IO.File]::Delete($path)
        [IO.Directory]::Delete($tmp)
    }
    & ssh.exe @mirrorSshOptions -T $SshHost "python3 $mirrorTool stage $mirrorRoot $Tag $hash" | Out-Host
    if ($LASTEXITCODE) { throw 'Update mirror staging failed. No latest change.' }
    foreach ($file in $inventory.files.Keys) {
        Assert-MirrorAsset "download/$Tag/$file" $inventory.files[$file]
    }
    return @{ inventory = $inventory; hash = $hash; hostAlias = $SshHost }
}

function Complete-UpdateStage($Stage) {
    $tag = $Stage.inventory.tag
    $hash = $Stage.hash
    if ($hash -cnotmatch '^[0-9a-f]{64}$' -or $tag -cnotmatch '^(android-)?v[0-9][0-9a-zA-Z.-]*$') {
        throw 'Invalid stage.'
    }
    & ssh.exe @mirrorSshOptions -T $Stage.hostAlias "python3 $mirrorTool activate $mirrorRoot $tag $hash" | Out-Host
    if ($LASTEXITCODE) { throw 'Could not confirm mirror activation. Retry with the same build.' }
    $name = if ($tag.StartsWith('android-')) { 'SmartRemote-Android.json' } else { 'SmartRemote-Windows-x64.json' }
    Assert-MirrorAsset "latest/download/$name" $Stage.inventory.files[$name]
    Write-Host "Confirmed primary update channel $tag"
}
