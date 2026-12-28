# PowerShell 7. Input is the per-second CSV from Summarize-Adaptive.ps1.
param([Parameter(Mandatory)][string]$Csv)
$ErrorActionPreference = 'Stop'
$rows = Import-Csv -LiteralPath $Csv
if ($rows.Count -ne 330) { throw 'Expected two sets of three 55 s trials' }
foreach ($version in 'before','after') {
    foreach ($offset in 0,23,46) {
        $trial = @($rows | Where-Object { $_.version -eq $version -and [int]$_.offset -eq $offset })
        if (($trial.sec -join ',') -ne ((0..54) -join ',')) { throw "Incomplete $version $offset" }
        $weak = $trial[3..36]
        $restored = $trial[37..54]
        $initial = [int]$weak[-1].target_kbps
        $raise = $full = $smooth = -1
        $cuts = 0
        for ($i = 0; $i -lt $restored.Count; ++$i) {
            $r = $restored[$i]
            if ([int]$r.target_kbps -lt [int]$trial[36 + $i].target_kbps) { ++$cuts }
            if ($raise -lt 0 -and [int]$r.target_kbps -gt $initial) { $raise = $i }
            if ($full -lt 0 -and [int]$r.target_kbps -eq 12000 -and [int]$r.fps_limit -eq 60) {
                $full = $i
            }
            if ($smooth -lt 0 -and $i -gt 0 -and [int]$r.frames -ge 55 -and
                [int]$restored[$i-1].frames -ge 55) { $smooth = $i - 1 }
        }
        [pscustomobject]@{
            version = $version
            offset = $offset
            start_kbps = $initial
            first_raise_s = $raise
            first_full_s = $full
            first_two_55fps_s = $smooth
            recovery_cuts = $cuts
            end_kbps = [int]$restored[-1].target_kbps
            first10_fps = ($restored[0..9] | Measure-Object frames -Average).Average
            recovered_fps = [math]::Round(($restored | Measure-Object frames -Average).Average, 2)
            weak_changes = ($weak | Measure-Object changes -Sum).Sum
            weak_gaps = ($weak | Measure-Object over250 -Sum).Sum
        }
    }
}
