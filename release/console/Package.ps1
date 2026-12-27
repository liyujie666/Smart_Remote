param(
    [string]$ServiceExe = "$PSScriptRoot\..\..\build\SmartRemoteConsole.exe",
    [string]$OutputDir = "$PSScriptRoot\..\..\dist\m5-console"
)
$ErrorActionPreference = 'Stop'
$exe = Get-Item -LiteralPath $ServiceExe
$version = $exe.VersionInfo.ProductVersion
if ($exe.Name -cne 'SmartRemoteConsole.exe' -or
    $exe.VersionInfo.OriginalFilename -cne $exe.Name -or
    $version -notmatch '^\d{1,3}\.\d{1,3}\.\d{1,5}$' -or
    $exe.VersionInfo.FileMajorPart -gt 255 -or $exe.VersionInfo.FileMinorPart -gt 255) {
    throw 'Expected a versioned SmartRemoteConsole.exe from the CMake build.'
}
$bytes = [IO.File]::ReadAllBytes($exe.FullName)
$offset = [BitConverter]::ToInt32($bytes, 0x3c)
if ($offset -lt 0 -or $offset -gt $bytes.Length - 6 -or
    [BitConverter]::ToUInt32($bytes, $offset) -ne 0x4550 -or
    [BitConverter]::ToUInt16($bytes, $offset + 4) -ne 0x8664) {
    throw 'Only the x64 service can be packaged.'
}

# InvokeMember works for the Windows Installer automation interface in both
# Windows PowerShell 5.1 and PowerShell 7, including indexed COM properties.
function Invoke-MsiMember($Object, $Member, [object[]]$Values = @(), $Kind = 'InvokeMethod') {
    # Pass the original .NET values, not PowerShell's extended path wrappers.
    for ($i = 0; $i -lt $Values.Count; $i++) { $Values[$i] = $Values[$i].PSObject.BaseObject }
    $Object.GetType().InvokeMember($Member, $Kind, $null, $Object, $Values)
}
function Close-MsiObject($Object) {
    if ($null -ne $Object) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($Object) }
}

$wi = New-Object -ComObject WindowsInstaller.Installer
$out = (New-Item -ItemType Directory -Force -Path $OutputDir).FullName
$stage = (New-Item -ItemType Directory -Path (Join-Path $out ([guid]::NewGuid().ToString('N')))).FullName
$msi = Join-Path $stage "SmartRemoteConsole-$version-x64.msi"
$cab = Join-Path $stage 'monitor.cab'
$gbk = [Text.Encoding]::GetEncoding(936)
$db = $summary = $view = $record = $null
try {
    & "$env:SystemRoot\System32\makecab.exe" $exe.FullName $cab | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Failed to create the single-file cabinet.' }

    $db = Invoke-MsiMember $wi OpenDatabase @($msi, 3)
    [IO.File]::WriteAllText("$stage\codepage.idt", "`r`n`r`n936`t_ForceCodepage`r`n", [Text.Encoding]::ASCII)
    Invoke-MsiMember $db Import @($stage, 'codepage.idt')

    # The manifest is a sequence of tabular Windows Installer archives.
    # Use ~ for tabs so empty trailing fields survive editor whitespace cleanup.
    $source = [IO.File]::ReadAllText("$PSScriptRoot\Tables.txt")
    $source = $source.Replace('@version@', $version).Replace('@size@', $exe.Length.ToString())
    $tables = @{}
    foreach ($block in ($source.Trim() -split '\r?\n\r?\n')) {
        $rows = $block.Replace('~', "`t") -split '\r?\n'
        $name = $rows[2].Split("`t")[0]
        if ($name -notmatch '^[A-Za-z]+$' -or $tables.ContainsKey($name)) { throw "Invalid table $name" }
        # Mark non-ASCII tables explicitly so import is independent of the host locale.
        if ($block -cmatch '[^\x00-\x7f]') { $rows[2] = "936`t" + $rows[2] }
        $tables[$name] = $rows
        [IO.File]::WriteAllLines("$stage\$name.idt", $rows, $gbk)
        Invoke-MsiMember $db Import @($stage, "$name.idt")
    }

    $view = Invoke-MsiMember $db OpenView @('INSERT INTO `_Streams` (`Name`, `Data`) VALUES (?, ?)')
    $record = Invoke-MsiMember $wi CreateRecord @(2)
    Invoke-MsiMember $record StringData @(1, 'monitor.cab') SetProperty
    Invoke-MsiMember $record SetStream @(2, $cab)
    Invoke-MsiMember $view Execute @($record)
    Close-MsiObject $record
    Close-MsiObject $view
    $record = $view = $null

    $summary = Invoke-MsiMember $db SummaryInformation @(12) GetProperty
    # PID_TEMPLATE sets x64/zh-CN. Word count 2 selects compressed media with
    # long names. Every rebuild has a fresh package code and one product ID.
    $properties = @{1 = 936; 2 = 'Installation Database'; 3 = 'Smart Remote Console'
        4 = 'Smart Remote'; 7 = 'x64;2052'; 9 = [guid]::NewGuid().ToString('B').ToUpperInvariant()
        14 = 500; 15 = 2; 18 = 'Smart Remote'; 19 = 2}
    foreach ($entry in $properties.GetEnumerator()) {
        Invoke-MsiMember $summary Property @($entry.Key, $entry.Value) SetProperty
    }
    Invoke-MsiMember $summary Persist
    Close-MsiObject $summary
    $summary = $null
    Invoke-MsiMember $db Commit
    Close-MsiObject $db
    $db = $null

    # Reopen as data only. Verify the archived service settings, stop/remove
    # actions, UI and all other tables before publishing the package.
    $db = Invoke-MsiMember $wi OpenDatabase @($msi, 0)
    $summary = Invoke-MsiMember $db SummaryInformation @(0) GetProperty
    foreach ($key in @(7, 9, 14, 15)) {
        if ((Invoke-MsiMember $summary Property @($key) GetProperty) -cne $properties[$key]) {
            throw "Installer summary property $key changed."
        }
    }
    $invalid = $false
    foreach ($name in $tables.Keys) {
        Invoke-MsiMember $db Export @($name, $stage, "$name.check")
        $rows = [IO.File]::ReadAllLines("$stage\$name.check", $gbk)
        $delta = Compare-Object -CaseSensitive $tables[$name] $rows
        if ($delta) {
            foreach ($row in $delta) { Write-Warning "$name $($row.SideIndicator) |$($row.InputObject)|" }
            $invalid = $true
        }
    }
    if ($invalid) { throw 'Installer table verification failed.' }
    $view = Invoke-MsiMember $db OpenView @('SELECT `Data` FROM `_Streams` WHERE `Name` = ''monitor.cab''')
    Invoke-MsiMember $view Execute
    $record = Invoke-MsiMember $view Fetch
    if (!$record -or (Invoke-MsiMember $record DataSize @(1) GetProperty) -ne (Get-Item $cab).Length) {
        throw 'Missing or truncated cabinet.'
    }
    # Read the embedded CAB without installing anything. msiReadStreamBytes
    # returns one byte per character, so Latin-1 reverses the mapping exactly.
    $stream = Invoke-MsiMember $record ReadStream @(1, [int](Get-Item $cab).Length, 1)
    $checkCab = Join-Path $stage 'verify.cab'
    [IO.File]::WriteAllBytes($checkCab, [Text.Encoding]::GetEncoding(28591).GetBytes($stream))
    & "$env:SystemRoot\System32\expand.exe" $checkCab "$stage\SmartRemoteConsole.exe" | Out-Null
    if ($LASTEXITCODE -ne 0 -or
        (Get-FileHash -LiteralPath "$stage\SmartRemoteConsole.exe").Hash -ne
        (Get-FileHash -LiteralPath $exe.FullName).Hash) {
        throw 'Embedded service does not match the input file.'
    }
    $file = Copy-Item -LiteralPath $msi -Destination $out -Force -PassThru
    Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256
} finally {
    foreach ($item in @($record, $view, $summary, $db, $wi)) { Close-MsiObject $item }
    # Only remove files in this invocation's own new staging directory.
    Get-ChildItem -LiteralPath $stage -File | Remove-Item -Force
    Remove-Item -LiteralPath $stage
}
