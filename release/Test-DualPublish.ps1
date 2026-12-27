# Offline transaction tests, no Git checkout, credentials or release binaries needed.
# Run in a fresh process: powershell -NoProfile -File release\Test-DualPublish.ps1
$ErrorActionPreference = 'Stop'
if ($MyInvocation.InvocationName -eq '.') { throw 'Run this test as a script.' }

function Assert-PublishTest($Condition, [string]$Reason) {
    if (!$Condition) { throw "Mock assertion failed: $Reason" }
}

# No wall-clock delay in offline tests. Check the bound on read-only retries.
function Start-Sleep([int]$Seconds) {
    Assert-PublishTest ($Seconds -ge 1 -and $Seconds -le 6) 'Unexpected readback delay'
    $mock.waits++
    Assert-PublishTest ($mock.waits -le 8) 'Too many retries'
}

function git {
    $script:LASTEXITCODE = 0
    $expected = "ls-remote --tags https://github.com/$($job.Repo).git refs/tags/$($job.Tag)"
    Assert-PublishTest (($args -join ' ') -ceq $expected) "Unexpected git command $args"
    if ($mock.release -and !$mock.release.draft) { return "$($job.Commit) refs/tags/$($job.Tag)" }
}

function gh {
    $script:LASTEXITCODE = 0
    $command = $args -join ' '
    $tagName = $job.Tag
    $repoName = $job.Repo
    if ($command -ceq "api repos/$repoName/commits/main --jq .sha") { return $job.Commit }
    if ($command -ceq "api repos/$repoName/commits/$tagName --jq .sha") {
        Assert-PublishTest ($mock.release -and !$mock.release.draft) 'Tag not public'
        $mock.checkedTag = $true
        if ($mock.fault -eq 'tag') { return ('f' * 40) }
        return $job.Commit
    }
    if ($command -ceq "api repos/$repoName/releases?per_page=100") {
        if (!$mock.release) { return '[]' }
        if ($mock.fault -eq 'invisible') { return '[]' }
        if ($mock.fault -eq 'lag' -and $mock.stale) {
            $mock.stale = $false
            return $mock.previous
        }
        return ConvertTo-Json -InputObject @($mock.release) -Depth 6 -Compress
    }
    if ($command -ceq "release view --repo $repoName --json tagName --jq .tagName") {
        Assert-PublishTest (!$mock.android) 'Android must not depend on the Windows latest release'
        return $mock.latest
    }
    Assert-PublishTest ($args[0] -ceq 'release' -and $args[2] -ceq $tagName -and
        $args -ccontains '--repo' -and $args -ccontains $repoName) "Unexpected gh command $command"
    if ($mock.fault -eq 'lag') {
        $mock.stale = $true
        $mock.previous = if (!$mock.release) { '[]' } else {
            ConvertTo-Json -InputObject @($mock.release) -Depth 6 -Compress
        }
    }
    switch ($args[1]) {
        'create' {
            Assert-PublishTest (!$mock.release -and $args -ccontains '--draft' -and
                $args -ccontains '--target' -and $args -ccontains $job.Commit -and
                $args -ccontains $job.NotesPath -and $args -ccontains "Smart Remote $tagName" -and
                ($args -ccontains '--prerelease') -eq $mock.android) 'Invalid draft creation'
            $mock.events += 'create'
            $mock.release = [ordered]@{
                tag_name = $tagName; name = "Smart Remote $tagName"; target_commitish = $job.Commit
                draft = $true; prerelease = $mock.android; assets = @()
                body = [IO.File]::ReadAllText($job.NotesPath).Replace([string][char]13, '')
            }
        }
        'upload' {
            $file = [IO.Path]::GetFileName($args[3])
            Assert-PublishTest ($mock.release.draft -and $job.Files.Contains($file) -and
                $mock.release.assets.name -cnotcontains $file -and $args -cnotcontains '--clobber') 'Invalid upload'
            $mock.events += 'upload'
            if ($mock.fault -eq 'upload' -and $mock.release.assets.Count -eq 1) {
                $script:LASTEXITCODE = 1
                return
            }
            $hash = (Get-FileHash -LiteralPath $args[3]).Hash.ToLowerInvariant()
            if ($mock.fault -eq 'digest') { $hash = '0' * 64 }
            $mock.release.assets += [ordered]@{ name = $file; state = 'uploaded'; digest = "sha256:$hash" }
        }
        'edit' {
            Assert-PublishTest ($mock.release.draft -and $args -ccontains '--draft=false' -and
                $args -ccontains '--target' -and $args -ccontains $job.Commit) 'Expected publication of draft'
            if ($mock.android) {
                Assert-PublishTest ($args -ccontains '--prerelease' -and $args -ccontains '--latest=false' -and
                    $args -cnotcontains '--latest') 'Android must preserve Windows latest'
            } else {
                Assert-PublishTest ($args -ccontains '--latest' -and $args -cnotcontains '--prerelease') 'Windows latest'
            }
            $mock.events += 'edit'
            if ($mock.fault -eq 'edit') { $script:LASTEXITCODE = 1; return }
            $mock.release.draft = $false
            if (!$mock.android) { $mock.latest = $tagName }
            if ($mock.fault -eq 'changed') { $mock.release.assets[0].digest = 'sha256:' + '0' * 64 }
            if ($mock.fault -eq 'lost') { $script:LASTEXITCODE = 1 }
        }
        default { throw "Unexpected gh command $command" }
    }
}

function Start-UpdateStage($Dir, $Tag, $SshHost) {
    Assert-PublishTest ($Dir -ceq $job.Dir -and $Tag -ceq $job.Tag -and $SshHost -ceq $job.SshHost -and
        $mock.release.assets.Count -eq $job.Files.Count) 'Incomplete GitHub assets or wrong stage'
    $mock.events += 'stage'
    if ($mock.fault -eq 'stage') { throw 'Simulated staging failure' }
    $assets = [ordered]@{}
    foreach ($file in $job.Files.Keys) {
        if ($file -match '\.(exe|json|apk)$') { $assets[$file] = $job.Files[$file].ToLowerInvariant() }
    }
    if ($mock.fault -eq 'mirrorDigest') { $assets[@($assets.Keys)[0]] = '0' * 64 }
    return @{ inventory = @{ tag = $Tag; files = $assets }; hostAlias = $SshHost; hash = 'b' * 64 }
}

function Complete-UpdateStage($Stage) {
    Assert-PublishTest ($Stage.inventory.tag -ceq $job.Tag -and $Stage.hostAlias -ceq $job.SshHost -and
        $mock.checkedTag -and !$mock.release.draft) 'Activation without confirmed GitHub publication'
    $mock.events += 'activate'
    if ($mock.fault -eq 'activate') { throw 'Simulated activation failure' }
}

function Test-PublishAttempt([string]$Events, [string]$Fault = '', [string]$ExpectedError = '') {
    $mock.events = @()
    $mock.waits = 0
    $mock.fault = $Fault
    $mock.checkedTag = $false
    $failure = $null
    try { Publish-RemoteRelease @job 6>$null | Out-Null } catch { $failure = $_ }
    if (!$ExpectedError -and $failure) { throw $failure }
    if ($ExpectedError -and (!$failure -or $failure.Exception.Message -notmatch $ExpectedError)) {
        throw "Expected $ExpectedError for $Fault, got [$failure]"
    }
    $actual = $mock.events -join ' '
    Assert-PublishTest ($actual -ceq $Events) "$($job.Tag) $Fault expected [$Events], got [$actual]"
    $script:attempts++
}

function Reset-PublishMock {
    $script:mock = @{ android = $job.Tag.StartsWith('android-'); release = $null; latest = 'v0.9.0' }
}

$savedPath = $env:PATH
$temp = Join-Path ([IO.Path]::GetTempPath()) ("SmartRemote-PublishTest-" + [guid]::NewGuid().ToString('N'))
$attempts = 0
try {
    # Prevent fallback to any real executable if the implementation changes.
    $env:PATH = ''
    . "$PSScriptRoot\GitHubRelease.ps1"
    [void][IO.Directory]::CreateDirectory($temp)
    foreach ($platform in 'Windows', 'Android') {
        $job = @{
            Repo = 'example/offline'; Commit = 'a' * 40; Dir = $temp; SshHost = 'offline'
            Files = [ordered]@{}; NotesPath = Join-Path $temp 'release-notes.md'
        }
        [IO.File]::WriteAllLines($job.NotesPath, [string[]]@($platform, 'Offline notes'))
        if ($platform -eq 'Windows') {
            $job.Tag = 'v0.10.0'
            $names = @('SmartRemote-Setup-x64.exe','SmartRemote-Update-x64.exe','SmartRemote-Windows-x64.json',
                'SmartRemote-Windows-x64.zip','SmartRemoteRelay-Windows-x64.zip','SmartRemote-Source.zip')
        } else {
            $job.Tag = 'android-v0.3.6-m5'
            $names = @('SmartRemote-Android-0.3.6-m5.apk','SmartRemote-Android.json','SHA256SUMS.txt')
        }
        foreach ($file in $names) {
            $asset = Join-Path $temp $file
            [IO.File]::WriteAllText($asset, "Offline fixture for $file")
            $job.Files[$file] = (Get-FileHash -LiteralPath $asset).Hash
        }
        $draft = 'create' + (' upload' * $names.Count)
        Reset-PublishMock
        Test-PublishAttempt "$draft stage edit activate" 'lag'
        Assert-PublishTest ($mock.waits -eq ($names.Count + 2)) 'Did not wait for every delayed write'
        Reset-PublishMock
        Test-PublishAttempt 'create' 'invisible' 'Cannot create draft'
        Assert-PublishTest ($mock.waits -eq 4) 'Missing draft must time out without duplicate creation'
        Reset-PublishMock
        Test-PublishAttempt "$draft stage edit activate"
        Test-PublishAttempt 'stage activate'
        Test-PublishAttempt '' 'tag' 'does not match'
        if ($platform -eq 'Windows') {
            $mock.latest = 'v0.11.0'
            Test-PublishAttempt '' 'superseded' 'GitHub latest is not'
            $mock.latest = $job.Tag
        }
        $mock.release.assets[0].digest = 'sha256:' + '0' * 64
        Test-PublishAttempt '' 'publicDigest' 'mismatched GitHub asset'
        Reset-PublishMock
        Test-PublishAttempt "$draft stage edit" 'changed' 'mismatched GitHub asset'
        Reset-PublishMock
        Test-PublishAttempt 'create upload' 'digest' 'mismatched GitHub asset'
        Reset-PublishMock
        Test-PublishAttempt 'create upload upload' 'upload' 'Upload incomplete'
        Test-PublishAttempt (('upload ' * ($names.Count - 1)) + 'stage edit activate')
        Reset-PublishMock
        Test-PublishAttempt "$draft stage" 'stage' 'Simulated staging failure'
        Test-PublishAttempt 'stage' 'mirrorDigest' 'Build changed while staging'
        Test-PublishAttempt 'stage edit' 'edit' 'publication unconfirmed'
        Test-PublishAttempt 'stage edit' 'lost' 'publication unconfirmed'
        Test-PublishAttempt 'stage activate' 'activate' 'Simulated activation failure'
        Test-PublishAttempt 'stage activate'
        Write-Host "$platform release ordering, integrity and retry checks passed."
    }
    Write-Host "$attempts offline publish checks passed."
} finally {
    $env:PATH = $savedPath
    if ([IO.Directory]::Exists($temp)) {
        foreach ($path in [IO.Directory]::GetFiles($temp)) { [IO.File]::Delete($path) }
        [IO.Directory]::Delete($temp)
    }
}
