[CmdletBinding()]
param(
    [ValidateSet('x86','x64')][string[]]$Architecture = @('x86','x64'),
    [ValidateSet('Debug','Release')][string[]]$Configuration = @('Debug','Release'),
    [ValidateRange(1,2)][int]$Jobs = 2,
    [switch]$Workflow,
    [switch]$Platform,
    [string]$RestartEvidence
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')
. (Join-Path $PSScriptRoot 's0-import-check.ps1')
$stamp = '{0:yyyyMMdd-HHmmss-fff}-{1}' -f [DateTime]::UtcNow, $PID
if ($Platform) { $Workflow = $true }
$stage = if ($Platform) { 's3' } elseif ($Workflow) { 's2' } else { 's1' }
$reportDir = Join-Path $S0Root "out\$stage-reports\$stamp"
$null = New-Item -ItemType Directory -Path $reportDir
$results = New-Object 'System.Collections.Generic.List[object]'
$cases = @('studio-chain', 'actions', 'refusal', 'lifecycle', 'worker-crash', 'agent-restart', 'cleanup-isolation',
    'verification-policy', 'reconnect-submission', 'missing-submission', 'history-retention', 'isolation-recovery', 'ipc-boundary')
$images = @('AutomationStudio', 'AutomationAgent', 'AutomationWorker', 'AutomationS1Tests')
if ($Platform) {
    $cases += @('workflow-branches', 'workflow-loops', 'task-queue', 'task-storage',
        'cli-client', 'tcp-client', 'platform-studio', 'platform-example')
    $images += 'AutomationCLI'
}
$fixtureNames = @($images + 'AutomationMockTarget' + 'AutomationS0Probe' + 'notepad')
$existing = @(Get-Process -Name $fixtureNames -ErrorAction SilentlyContinue | ForEach-Object Id)
if ($Workflow) { $cases += @('workflow-chain', 'workflow-failures', 'workflow-studio', 'workflow-groups', 'journal-migration') }

function Add-Check($name, $arch, $config, $status, $detail, $artifact, $required = $true) {
    $results.Add([pscustomobject]@{
        name = $name; architecture = $arch; configuration = $config; required = $required
        status = $status; detail = $detail; log = $artifact
    })
    Write-Host ('{0,-7} {1,-4} {2,-7} {3} {4}' -f $status, $arch, $config, $name, $detail)
}

function Invoke-Case($program, $name, $caseDir, $log) {
    $process = New-Object Diagnostics.Process
    $process.StartInfo.FileName = $program
    $process.StartInfo.Arguments = '{0} "{1}"' -f $name, $caseDir
    $process.StartInfo.UseShellExecute = $false
    $process.StartInfo.RedirectStandardOutput = $true
    $process.StartInfo.RedirectStandardError = $true
    $process.StartInfo.StandardOutputEncoding = [Text.Encoding]::UTF8
    $process.StartInfo.StandardErrorEncoding = [Text.Encoding]::UTF8
    $started = $false
    $code = $null
    $detail = $null
    $readers = $null
    $watch = [Diagnostics.Stopwatch]::StartNew()
    try {
        $started = $process.Start()
        if (!$started) { throw 'Cannot start integration test.' }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $readers = [System.Threading.Tasks.Task[]]@($stdout, $stderr)
        if (!$process.WaitForExit(50000)) { throw 'Integration test exceeded its 50-second deadline.' }
        $code = $process.ExitCode
    } catch { $detail = $_.Exception.Message }
    finally {
        try {
            if ($started -and !$process.HasExited) {
                $process.Kill()
                if (!$process.WaitForExit(5000)) { throw 'Integration test did not terminate.' }
            }
            if ($readers -and ![System.Threading.Tasks.Task]::WaitAll($readers, 3500)) {
                throw 'Integration test logs failed to drain.'
            }
        } catch { $detail = "$detail $($_.Exception.Message)" }
        finally { $process.Dispose() }
    }
    $output = @(
        if ($stderr -and $stderr.Status -eq 'RanToCompletion') { $stderr.Result.Trim() }
        if ($stdout -and $stdout.Status -eq 'RanToCompletion') { $stdout.Result.Trim() }
    ) | Where-Object { $_ }
    $status = if (!$detail -and $code -eq 0) { 'PASS' } elseif (!$detail -and $code -eq 77) { 'NOT_RUN' } else { 'FAIL' }
    if (!$detail) { $detail = "Exit $code" }
    @("$status ($($watch.ElapsedMilliseconds) ms) $detail"; $output) | Set-Content -LiteralPath $log -Encoding UTF8
    if ($status -ne 'PASS' -and $output) { $detail = "$detail | " + ($output -join ' | ') }
    [pscustomobject]@{ Status = $status; Detail = $detail }
}

$environment = $null
$tools = $null
try {
    $environment = & (Join-Path $PSScriptRoot 'check-environment.ps1')
    $tools = Get-S0Tools
    & (Join-Path $S0Root 'tests\check-s0-acceptance.ps1') | Out-Host
    Add-Check 'environment-and-S0-gate' $null $null 'PASS' $null $null
} catch {
    Add-Check 'environment-and-S0-gate' $null $null 'FAIL' $_.Exception.Message $null
}
foreach ($arch in $Architecture) {
    foreach ($config in $Configuration) {
        $label = "$arch-$config"
        $directory = Join-Path $S0Root "out\$arch\$config"
        $buildLog = Join-Path $reportDir "$label-build.log"
        $blocked = $null
        try {
            if (!$tools) { throw 'Toolchain unavailable.' }
            Invoke-S0Build -Architecture $arch -Configuration $config -Jobs $Jobs 2>&1 |
                Tee-Object -FilePath $buildLog | Out-Host
            Add-Check 'build' $arch $config 'PASS' $null $buildLog
        } catch {
            $blocked = $_.Exception.Message
            Add-Check 'build' $arch $config 'FAIL' $blocked $buildLog
        }
        $configuredCases = @($cases)
        if ($Workflow -and $arch -eq 'x64' -and $config -eq 'Release') { $configuredCases += 'workflow-notepad' }
        foreach ($test in $configuredCases) {
            if ($blocked) {
                Add-Check $test $arch $config 'NOT_RUN' 'Build failed.' $null
                continue
            }
            $log = Join-Path $reportDir "$label-$test.log"
            $caseDir = Join-Path $reportDir "$label-$test"
            $result = Invoke-Case (Join-Path $directory 'AutomationS1Tests.exe') $test $caseDir $log
            Add-Check $test $arch $config $result.Status $result.Detail $log
        }
        foreach ($image in $images) {
            if ($blocked) {
                Add-Check "imports-$image" $arch $config 'NOT_RUN' 'Build failed.' $null
                continue
            }
            $log = Join-Path $reportDir "$label-$image.imports.log"
            try {
                $detail = Test-S0Imports -Dumpbin $tools.Dumpbin -Image (Join-Path $directory "$image.exe") -Architecture $arch -Log $log
                Add-Check "imports-$image" $arch $config 'PASS' $detail $log
            } catch { Add-Check "imports-$image" $arch $config 'FAIL' $_.Exception.Message $log }
        }
    }
}
Add-Check 'windows-7-sp1' $null $null 'NOT_RUN' 'Physical host deferred.' $null $false
Add-Check 'windows-10' $null $null 'NOT_RUN' 'Physical host deferred.' $null $false
Add-Check 'multiple-monitors' $null $null 'NOT_RUN' 'Physical multi-display validation deferred; see S0 case details.' $null $false
if ($Workflow) {
    if ('x64' -notin $Architecture -or 'Release' -notin $Configuration) {
        Add-Check 'workflow-notepad' 'x64' 'Release' 'NOT_RUN' 'The real-app case requires the x64 Release configuration.' $null
    }
    $remaining = @(Get-Process -Name $fixtureNames -ErrorAction SilentlyContinue | Where-Object { $_.Id -notin $existing })
    if ($remaining) {
        Add-Check 'test-process-cleanup' $null $null 'FAIL' (($remaining | ForEach-Object { "$($_.Name) $($_.Id)" }) -join ', ') $null
    } else {
        Add-Check 'test-process-cleanup' $null $null 'PASS' 'No new test process remains.' $null
    }
    Add-Check 'industrial-application' $null $null 'NOT_RUN' 'No authorized industrial application or business fixture supplied.' $null $false
}
$head = & git -C $S0Root rev-parse HEAD
if ($Platform) {
    if ($RestartEvidence) {
        try {
            $restart = Get-Content -LiteralPath $RestartEvidence -Raw | ConvertFrom-Json
            $restartProgram = Join-Path $S0Root 'out\x64\Release\AutomationS1Tests.exe'
            if ($restart.name -ne 'windows-restart' -or $restart.gitHead -ne $head -or
                $restart.status -ne 'PASS' -or $restart.priorBoot -eq $restart.currentBoot -or
                $restart.binaryHash -ne (Get-FileHash -LiteralPath $restartProgram -Algorithm SHA256).Hash) {
                throw 'Invalid Windows reboot evidence for this commit and test image.'
            }
            Add-Check 'windows-restart' 'x64' 'Release' 'PASS' $restart.detail $RestartEvidence
        } catch {
            Add-Check 'windows-restart' 'x64' 'Release' 'FAIL' $_.Exception.Message $RestartEvidence
        }
    } else {
        Add-Check 'windows-restart' 'x64' 'Release' 'NOT_RUN' 'Separate physical restart evidence was not supplied.' $null $false
    }
    Add-Check 'lan-encrypted-transport' $null $null 'NOT_RUN' 'Only authenticated IPv4 loopback is enabled.' $null $false
}
$counts = [ordered]@{}
foreach ($status in @('PASS', 'FAIL', 'NOT_RUN')) {
    $counts[$status] = @($results | Where-Object Status -eq $status).Count
}
$acceptance = Get-RequiredAcceptance $results
$dirty = [bool](& git -C $S0Root status --porcelain)
[ordered]@{
    schemaVersion = 1; gitHead = $head; sourceHasChanges = $dirty; environment = $environment
    recordedAtUtc = [DateTime]::UtcNow.ToString('o'); acceptance = $acceptance; counts = $counts
    results = $results.ToArray()
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $reportDir 'report.json') -Encoding UTF8
$summary = @("$($stage.ToUpperInvariant()) $stamp", "Acceptance $acceptance", "PASS $($counts.PASS) | FAIL $($counts.FAIL) | NOT_RUN $($counts.NOT_RUN)", '')
$summary += $results | ForEach-Object {
    '{0,-7} {1,-4} {2,-7} {3} {4}' -f $_.status, $_.architecture, $_.configuration, $_.name, $_.detail
}
$summary | Set-Content -LiteralPath (Join-Path $reportDir 'summary.txt') -Encoding UTF8
Write-Host "Report directory $reportDir"
if ($acceptance -eq 'FAIL') { exit 1 }
if ($acceptance -eq 'INCOMPLETE') { exit 2 }
