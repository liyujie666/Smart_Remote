# PowerShell 7. Parse two completed ui_tests adaptiveQuality logs.
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After,
    [Parameter(Mandatory)][string]$Csv
)
$ErrorActionPreference = 'Stop'
$columns = 'offset','sec','link_kbps','target_kbps','height','fps_limit','changes','frames',
           'bytes','peak_bytes','idr','over250','p95_ms','max_gap_ms','tail_ms','text_mae','wire_bytes'
$rows = foreach ($version in 'before','after') {
    $path = if ($version -eq 'before') { $Before } else { $After }
    $log = Get-Content -LiteralPath $path
    if (!($log -match 'PASS.*::adaptiveQuality\(')) { throw "No passing trial in $path" }
    $i = 0
    foreach ($line in $log) {
        if ($line -notmatch ' adaptive (\d+ .*)$') { continue }
        $values = $Matches[1].Trim() -split '\s+'
        if ($values.Count -ne $columns.Count -or [int]$values[1] -ne ($i % 55) -or
            [int]$values[0] -ne (23 * [Math]::Floor($i / 55))) { throw "Malformed row $line" }
        $row = [ordered]@{ version = $version }
        for ($j = 0; $j -lt $columns.Count; ++$j) {
            $row[$columns[$j]] = [double]$values[$j]
        }
        [pscustomobject]$row
        ++$i
    }
    if ($i -ne 165) { throw "Expected three complete 55 s trials in $path, found $i rows" }
}
$rows | Export-Csv -LiteralPath $Csv -UseQuotes AsNeeded
foreach ($group in $rows | Group-Object version) {
    foreach ($phase in @(@(3,24), @(25,36), @(37,54), @(3,36))) {
        $part = $group.Group | Where-Object { $_.sec -ge $phase[0] -and $_.sec -le $phase[1] }
        [pscustomobject]@{
            version = $group.Name
            seconds = $phase -join '-'
            fps = [Math]::Round(($part | Measure-Object frames -Average).Average, 2)
            wireKbps = [Math]::Round(($part | Measure-Object wire_bytes -Average).Average * 0.008)
            changes = ($part | Measure-Object changes -Sum).Sum
            over250 = ($part | Measure-Object over250 -Sum).Sum
            maxGap = ($part | Measure-Object max_gap_ms -Maximum).Maximum
            textMAE = [Math]::Round(($part | Where-Object text_mae -ge 0 | Measure-Object text_mae -Average).Average, 2)
        }
    }
}
