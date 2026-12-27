# Both platforms use the same release transaction. A public, matching GitHub
# release can be resumed after losing the response or failing mirror activation.
function Publish-RemoteRelease {
    param(
        [string]$Repo, [string]$Tag, [string]$Commit, [string]$Dir,
        [System.Collections.IDictionary]$Files, [string]$NotesPath, [string]$SshHost
    )
    $android = $Tag.StartsWith('android-v')
    $title = "Smart Remote $Tag"
    $notes = [IO.File]::ReadAllText($NotesPath).Replace([string][char]13, '').Trim()
    $remote = gh api "repos/$Repo/commits/main" --jq '.sha'
    if ($LASTEXITCODE -ne 0 -or $remote -cne $Commit) {
        throw 'Check gh authentication and push the built commit to main first.'
    }

    function Get-MatchingRelease {
        $list = gh api "repos/$Repo/releases?per_page=100" | ConvertFrom-Json
        if ($LASTEXITCODE -ne 0) { throw 'Could not read GitHub releases.' }
        $found = @($list | Where-Object { $_.tag_name -ceq $Tag })
        if (!$found.Count) { return }
        $item = $found[0]
        if ($found.Count -ne 1 -or $item.prerelease -ne $android -or $item.target_commitish -cne $Commit -or
            $item.name -cne $title -or $item.body.Replace([string][char]13, '').Trim() -cne $notes) {
            throw "Conflicting GitHub release for $Tag."
        }
        $seen = @{}
        foreach ($asset in $item.assets) {
            if ($Files.Keys -cnotcontains $asset.name -or $seen.ContainsKey($asset.name) -or
                $asset.state -cne 'uploaded' -or $asset.digest -ne ('sha256:' + $Files[$asset.name])) {
                throw "Unexpected or mismatched GitHub asset: $($asset.name)"
            }
            $seen[$asset.name] = $true
        }
        if (!$item.draft -and $seen.Count -ne $Files.Count) { throw 'Incomplete public GitHub release.' }
        return $item
    }

    function Wait-ReleaseReadback([string]$Asset, [switch]$Public) {
        # The REST listing may lag a successful create/upload/edit. Repeat GET
        # only. A conflicting tag, digest or commit still fails immediately.
        foreach ($delay in 0, 1, 2, 4, 6) {
            if ($delay) { Start-Sleep -Seconds $delay }
            $snapshot = Get-MatchingRelease
            if (!$snapshot -or ($Public -and $snapshot.draft)) { continue }
            if ($Asset -and $snapshot.assets.name -cnotcontains $Asset) { continue }
            return $snapshot
        }
    }

    function Assert-PublishedTag {
        $published = gh api "repos/$Repo/commits/$Tag" --jq '.sha'
        if ($LASTEXITCODE -ne 0 -or $published -cne $Commit) { throw "GitHub tag $Tag does not match this build." }
        if (!$android) {
            $latest = gh release view --repo $Repo --json tagName --jq '.tagName'
            if ($LASTEXITCODE -ne 0 -or $latest -cne $Tag) { throw "GitHub latest is not $Tag. Check before retrying." }
        }
    }

    $item = Get-MatchingRelease
    if ($item -and !$item.draft) {
        Assert-PublishedTag
        Write-Host "GitHub already published $Tag. Resuming mirror sync."
    } else {
        if (!$android) {
            $latest = gh release view --repo $Repo --json tagName --jq '.tagName'
            if ($LASTEXITCODE -ne 0 -or $latest -cnotmatch '^v\d+\.\d+\.\d+$' -or
                [version]$latest.Substring(1) -ge [version]$Tag.Substring(1)) {
                throw 'Could not confirm a strictly newer Windows version.'
            }
        }
        $tags = git ls-remote --tags "https://github.com/$Repo.git" "refs/tags/$Tag"
        if ($LASTEXITCODE -ne 0 -or $tags) { throw "Cannot confirm that $Tag is unused." }
        if (!$item) {
            $flags = @(if ($android) { '--prerelease' })
            gh release create $Tag --repo $Repo --target $Commit --draft --title $title --notes-file $NotesPath @flags
            $item = Wait-ReleaseReadback
            if (!$item -or !$item.draft) { throw "Cannot create draft for $Tag." }
        }
        foreach ($name in $Files.Keys) {
            if ($item.assets.name -ccontains $name) { continue }
            gh release upload $Tag "$Dir\$name" --repo $Repo
            # Even if an upload response was lost, trust only the server digest.
            $item = Wait-ReleaseReadback -Asset $name
            if (!$item -or !$item.draft -or $item.assets.name -cnotcontains $name) {
                throw "Upload incomplete: $name. Retry -Publish with the same build."
            }
        }
    }
    if ($item.assets.Count -ne $Files.Count) { throw 'Incomplete release.' }

    # Versioned files must be reachable and verified before either latest changes.
    $stage = Start-UpdateStage $Dir $Tag $SshHost
    if (!$stage -or $stage.inventory.tag -cne $Tag -or !$stage.inventory.files.Count) { throw 'Missing mirror receipt.' }
    foreach ($file in $stage.inventory.files.Keys) {
        if ($Files[$file] -ne $stage.inventory.files[$file]) { throw "Build changed while staging $file." }
    }
    if ($item.draft) {
        $flags = @(if ($android) { '--prerelease'; '--latest=false' } else { '--latest' })
        gh release edit $Tag --repo $Repo --target $Commit --draft=false @flags
        if ($LASTEXITCODE -ne 0) { throw 'GitHub publication unconfirmed. Retry -Publish with the same build.' }
        $item = Wait-ReleaseReadback -Public
        if (!$item -or $item.draft) { throw 'GitHub release not public. Retry with the same build.' }
        Assert-PublishedTag
    }
    Complete-UpdateStage $stage
}
