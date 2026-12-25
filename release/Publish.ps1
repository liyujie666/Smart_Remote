param(
    [switch]$Publish,
    [switch]$RecordBuild,
    [string]$PackageDir = (Join-Path $PSScriptRoot '..\dist')
)

# No network writes unless -Publish is explicitly requested.
$ErrorActionPreference = 'Stop'
$repo = 'liyujie666/Smart_Remote'
$dir = (Resolve-Path -LiteralPath $PackageDir).Path
$receipt = Join-Path $dir 'release-build.json'
$names = @('SmartRemote-Setup-x64.exe','SmartRemote-Update-x64.exe','SmartRemote-Windows-x64.json',
           'SmartRemote-Windows-x64.zip','SmartRemoteRelay-Windows-x64.zip','SmartRemote-Source.zip')
if ($Publish -and $RecordBuild) { throw 'Recording a build and publishing are separate steps.' }
Push-Location "$PSScriptRoot\.."
try {
    $commit = git rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Run inside a Git checkout.' }
    $dirty = git status --porcelain
    if ($LASTEXITCODE -ne 0 -or $dirty) {
        if ($RecordBuild) {
            Write-Warning 'Local test build only. Commit the changes and rebuild before publishing.'
            return
        }
        throw 'Commit changes and build from a clean working tree before publishing.'
    }
    $version = (Get-Content -LiteralPath 'build\version.txt' -Raw).Trim()
    $tag = "v$version"
    if ($RecordBuild) {
        # Git export includes only committed source, never the local signing key or ignored files.
        git archive --format=zip --output="$dir\SmartRemote-Source.zip" HEAD
        if ($LASTEXITCODE -ne 0) { throw 'Cannot export tracked source files.' }
    }
    $files = [ordered]@{}
    foreach ($name in $names) {
        $files[$name] = (Get-FileHash -LiteralPath "$dir\$name" -Algorithm SHA256).Hash
    }
    $record = [ordered]@{ version = $version; commit = $commit; files = $files } | ConvertTo-Json -Depth 4
    if ($RecordBuild) {
        [IO.File]::WriteAllText($receipt, $record, [Text.Encoding]::ASCII)
        Write-Host "Verified release build for $tag at $commit"
        return
    }
    $saved = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
    if ($saved.version -cne $version -or $saved.commit -cne $commit) { throw 'Rebuild with build.ps1 -Installer.' }
    foreach ($name in $names) {
        if ($saved.files.$name -cne $files[$name]) { throw "Changed release asset: $name" }
        Write-Host "$name  $($files[$name])"
    }
    Write-Host "$repo $tag $commit"
    if (!$Publish) {
        Write-Host 'Preview only. Use -Publish to create the GitHub release.'
        return
    }
    $remote = gh api "repos/$repo/commits/main" --jq '.sha'
    if ($LASTEXITCODE -ne 0 -or $remote -cne $commit) { throw 'Check gh authentication and push the built commit to main first.' }
    $latest = gh release view --repo $repo --json tagName --jq '.tagName'
    if ($LASTEXITCODE -ne 0 -or [version]$latest.TrimStart('v') -ge [version]$version) {
        throw 'Could not confirm a strictly newer release.'
    }
    $tags = git ls-remote --tags "https://github.com/$repo.git" "refs/tags/$tag"
    if ($LASTEXITCODE -ne 0 -or $tags) { throw "Cannot confirm that $tag is unused." }
    $notes = [IO.File]::ReadAllText("$PSScriptRoot\release-template.md").Replace('{tag}', $tag).
        Replace('{notes}', [IO.File]::ReadAllText("$PSScriptRoot\notes.md").Trim()).
        Replace('{sha256}', $files['SmartRemote-Setup-x64.exe'])
    $notesPath = Join-Path $dir 'release-notes.md'
    [IO.File]::WriteAllText($notesPath, $notes, [Text.UTF8Encoding]::new($false))
    function Get-RemoteDraft {
        $list = gh api "repos/$repo/releases?per_page=100" | ConvertFrom-Json
        if ($LASTEXITCODE -ne 0) { throw 'Could not read GitHub releases.' }
        $matchesForTag = @($list | Where-Object { $_.tag_name -ceq $tag })
        if (!$matchesForTag.Count) { return }
        $item = $matchesForTag[0]
        if ($matchesForTag.Count -ne 1 -or !$item.draft -or $item.prerelease -or
            $item.target_commitish -cne $commit -or $item.name -cne "Smart Remote $tag" -or
            $item.body.Replace("`r`n", "`n").Trim() -cne $notes.Replace("`r`n", "`n").Trim()) {
            throw "Conflicting release or draft for $tag. Check GitHub before retrying."
        }
        foreach ($asset in $item.assets) {
            if ($names -cnotcontains $asset.name -or $asset.state -ne 'uploaded' -or
                    $asset.digest -ne ('sha256:' + $files[$asset.name])) {
                throw "Unexpected or mismatched asset in draft: $($asset.name)"
            }
        }
        return $item
    }

    $draft = Get-RemoteDraft
    if (!$draft) {
        gh release create $tag --repo $repo --target $commit --draft --title "Smart Remote $tag" --notes-file $notesPath
        $draft = Get-RemoteDraft
        if (!$draft) { throw "Cannot create draft for $tag." }
    }
    foreach ($name in $names) {
        if ($draft.assets.name -ccontains $name) { continue }
        # A lost success response can surface as a duplicate name on a retry.
        # Trust only the server's uploaded state and digest, never overwrite an asset.
        gh release upload $tag "$dir\$name" --repo $repo
        $draft = Get-RemoteDraft
        if (!$draft -or $draft.assets.name -cnotcontains $name) {
            throw "Upload incomplete: $name. Retry -Publish with the same build."
        }
        Write-Host "Verified GitHub asset $name"
    }
    if ($draft.assets.Count -ne $names.Count) { throw 'Incomplete draft.' }
    gh release edit $tag --repo $repo --target $commit --draft=false --latest
    if ($LASTEXITCODE -ne 0) { throw 'Could not confirm publication. Check GitHub before retrying.' }
} finally { Pop-Location }
