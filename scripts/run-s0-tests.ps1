[CmdletBinding()]
param(
    [ValidateSet('x86','x64')][string[]]$Architecture = @('x86','x64'),
    [ValidateSet('Debug','Release')][string[]]$Configuration = @('Debug','Release'),
    [ValidateRange(1,2)][int]$Jobs = 2,
    [switch]$NoBuild,
    [switch]$SkipInput
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')
. (Join-Path $PSScriptRoot 's0-import-check.ps1')

$stamp = '{0:yyyyMMdd-HHmmss-fff}-{1}' -f [DateTime]::UtcNow, $PID
$reportDir = Join-Path $S0Root "out\reports\$stamp"
$null = New-Item -Path $reportDir -ItemType Directory
$results = New-Object 'System.Collections.Generic.List[object]'

$cases = [ordered]@{
    'S0-03' = @('mock-launch')
    'S0-04' = @('uia', 'uia-cursor')
    'S0-05' = @('win32', 'msaa', 'win32-hang')
    'S0-06' = @('input', 'input-150dpi', 'input-multimonitor')
    'S0-07' = @('probe-cleanup', 'job-normal', 'job-abnormal', 'job-crash', 'job-timeout',
        'job-external', 'job-bind-reject', 'job-target-independent')
    'S0-08' = @('pipe-messages', 'pipe-client-exit', 'pipe-server-exit', 'pipe-timeout',
        'tcp-stream', 'tcp-length', 'tcp-timeout', 'tcp-disconnect')
}
$windows = $null
try {
    $windows = & (Join-Path $PSScriptRoot 'check-environment.ps1')
    $tools = Get-S0Tools
    $environmentError = $null
} catch {
    $tools = $null
    $environmentError = $_.Exception.Message
}

function Add-S0Result {
    param($phase, $task, $name, $arch, $config, $status, $detail, $log, $exitCode, $duration)
    $required = $phase -ne 'S0-C' -and $name -ne 'input-multimonitor'
    $results.Add([pscustomobject]@{
        phase = $phase; task = $task; name = $name; architecture = $arch; configuration = $config
        required = $required
        status = $status; detail = $detail; log = $log; exitCode = $exitCode; durationMs = $duration
    })
    Write-Host ('{0,-7} {1,-4} {2,-7} {3} {4}' -f $status, $arch, $config, $name, $detail)
}

function Invoke-S0Probe {
    param($probe, $testName, $log)
    $process = New-Object Diagnostics.Process
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $started = $false
    $stdout = $null
    $stderr = $null
    $code = $null
    $detail = $null
    $status = 'FAIL'
    try {
        $process.StartInfo.FileName = $probe
        $process.StartInfo.Arguments = "--supervise $testName"
        $process.StartInfo.RedirectStandardInput = $true
        $process.StartInfo.UseShellExecute = $false
        $process.StartInfo.RedirectStandardOutput = $true
        $process.StartInfo.RedirectStandardError = $true
        $process.StartInfo.StandardOutputEncoding = [Text.Encoding]::UTF8
        $process.StartInfo.StandardErrorEncoding = [Text.Encoding]::UTF8
        $started = $process.Start()
        if (!$started) { throw 'Could not start probe.' }
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.StandardInput.Close()
        if ($process.WaitForExit(27000)) {
            $code = $process.ExitCode
            switch ($code) {
                0 { $status = 'PASS' }
                77 { $status = 'NOT_RUN' }
            }
        } else {
            $detail = 'Probe supervisor exceeded the 27-second deadline.'
        }
    } catch {
        $detail = $_.Exception.Message
    } finally {
        try {
            if ($started -and !$process.HasExited) {
                $process.Kill()
                if (!$process.WaitForExit(5000)) { throw 'Probe did not terminate.' }
            }
            if ($stdout -and $stderr) {
                $readers = [System.Threading.Tasks.Task[]]@($stdout, $stderr)
                if (![System.Threading.Tasks.Task]::WaitAll($readers, 3000)) { throw 'Probe logs did not drain.' }
            }
        } catch {
            $status = 'FAIL'
            $detail = "$detail Cleanup: $($_.Exception.Message)"
        } finally {
            $process.Dispose()
        }
    }
    $lines = @(
        if ($stderr -and $stderr.Status -eq 'RanToCompletion') { $stderr.Result.Trim() }
        if ($stdout -and $stdout.Status -eq 'RanToCompletion') { $stdout.Result.Trim() }
    ) | Where-Object { $_ }
    if (!$detail) { $detail = ($lines -join ' | ') }
    if (!$detail) { $detail = "Probe exit code $code" }
    @($status; $lines; if (!$lines) { $detail }) | Set-Content -LiteralPath $log -Encoding UTF8
    [pscustomobject]@{ Status = $status; Detail = $detail; ExitCode = $code; Ms = $watch.ElapsedMilliseconds }
}

if ($tools) { Add-S0Result 'S0-A' 'S0-01' 'environment' $null $null 'PASS' $null $null $null $null }
else { Add-S0Result 'S0-A' 'S0-01' 'environment' $null $null 'FAIL' $environmentError $null $null $null }
try {
    & (Join-Path $S0Root 'tests\check-s0-acceptance.ps1') | Out-Host
    Add-S0Result 'S0-A' 'S0-10' 'required-acceptance-policy' $null $null 'PASS' $null $null $null $null
} catch {
    Add-S0Result 'S0-A' 'S0-10' 'required-acceptance-policy' $null $null 'FAIL' $_.Exception.Message $null $null $null
}

foreach ($arch in $Architecture) {
    foreach ($config in $Configuration) {
        $label = "$arch-$config"
        $directory = Join-Path $S0Root "out\$arch\$config"
        $probe = Join-Path $directory 'AutomationS0Probe.exe'
        $mock = Join-Path $directory 'AutomationMockTarget.exe'
        $buildLog = Join-Path $reportDir "$label-build.log"
        $blocked = $null
        if (!$NoBuild -and $tools) {
            try {
                Invoke-S0Build -Architecture $arch -Configuration $config -Jobs $Jobs 2>&1 |
                    Tee-Object -FilePath $buildLog | Out-Host
                Add-S0Result 'S0-A' 'S0-02' 'build' $arch $config 'PASS' $null $buildLog 0 $null
            } catch {
                $blocked = "Build failed: $($_.Exception.Message)"
                Add-S0Result 'S0-A' 'S0-02' 'build' $arch $config 'FAIL' $blocked $buildLog $null $null
            }
        } else {
            if (!$NoBuild) { $blocked = 'Toolchain check failed.' }
            $reason = if ($NoBuild) { 'Existing artifacts requested.' } else { $blocked }
            Add-S0Result 'S0-A' 'S0-02' 'build' $arch $config 'NOT_RUN' $reason $null $null $null
        }
        if (!$blocked -and (!(Test-Path -LiteralPath $probe) -or !(Test-Path -LiteralPath $mock))) {
            $blocked = 'Probe or mock executable is missing.'
        }
        foreach ($task in $cases.Keys) {
            foreach ($name in $cases[$task]) {
                $reason = $blocked
                if (!$reason -and $SkipInput -and ($name -like 'input*' -or $name -eq 'uia-cursor')) {
                    $reason = 'Input tests disabled by -SkipInput.'
                }
                if ($reason) {
                    Add-S0Result 'S0-A' $task $name $arch $config 'NOT_RUN' $reason $null $null $null
                } else {
                    $log = Join-Path $reportDir "$label-$name.log"
                    $outcome = Invoke-S0Probe $probe $name $log
                    Add-S0Result 'S0-A' $task $name $arch $config $outcome.Status $outcome.Detail $log $outcome.ExitCode $outcome.Ms
                }
            }
        }
        foreach ($image in @($mock, $probe)) {
            $name = 'imports-' + [IO.Path]::GetFileNameWithoutExtension($image)
            if ($blocked -or !$tools) {
                $reason = if ($blocked) { $blocked } else { 'dumpbin unavailable.' }
                Add-S0Result 'S0-B' 'S0-09' $name $arch $config 'NOT_RUN' $reason $null $null $null
                continue
            }
            $log = Join-Path $reportDir "$label-$name.log"
            try {
                $detail = Test-S0Imports -Dumpbin $tools.Dumpbin -Image $image -Architecture $arch -Log $log
                Add-S0Result 'S0-B' 'S0-09' $name $arch $config 'PASS' $detail $log 0 $null
            } catch {
                Add-S0Result 'S0-B' 'S0-09' $name $arch $config 'FAIL' $_.Exception.Message $log $null $null
            }
        }
    }
}
Add-S0Result 'S0-C' 'compatibility' 'windows-7-sp1' $null $null 'NOT_RUN' 'Physical host deferred.' $null $null $null
Add-S0Result 'S0-C' 'compatibility' 'windows-10' $null $null 'NOT_RUN' 'Physical host deferred.' $null $null $null

$counts = [ordered]@{}
foreach ($status in @('PASS', 'FAIL', 'NOT_RUN')) {
    $counts[$status] = @($results | Where-Object Status -eq $status).Count
}
$head = $null
$sourceHasChanges = $null
$git = Get-Command git.exe -ErrorAction SilentlyContinue
if ($git -and (Test-Path -LiteralPath (Join-Path $S0Root '.git'))) {
    $head = & $git.Source -C $S0Root rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { $head = $null }
    $statusLines = & $git.Source -C $S0Root status --porcelain
    if ($LASTEXITCODE -eq 0) { $sourceHasChanges = [bool]$statusLines }
}
$acceptance = Get-RequiredAcceptance $results
$report = [ordered]@{
    schemaVersion = 2; recordedAtUtc = [DateTime]::UtcNow.ToString('o'); gitHead = $head
    sourceHasChanges = $sourceHasChanges; environment = $windows
    acceptance = $acceptance; counts = $counts; results = $results.ToArray()
}
$report | ConvertTo-Json -Depth 8 | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $reportDir 'report.json')
$summary = @("S0 $stamp", "Acceptance $acceptance", "PASS $($counts.PASS) | FAIL $($counts.FAIL) | NOT_RUN $($counts.NOT_RUN)", '')
$summary += $results | ForEach-Object {
    ('{0,-7} {1} {2} {3,-4} {4,-7} {5} {6}' -f $_.status, $_.phase, $_.task,
        $_.architecture, $_.configuration, $_.name, $_.detail)
}
$summary | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $reportDir 'summary.txt')
Write-Host "Report directory $reportDir"
if ($acceptance -eq 'FAIL') { exit 1 }
if ($acceptance -eq 'INCOMPLETE') { exit 2 }
