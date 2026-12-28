[CmdletBinding(DefaultParameterSetName = 'Prepare')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Prepare')][switch]$Prepare,
    [Parameter(Mandatory, ParameterSetName = 'Verify')][switch]$Verify,
    [Parameter(Mandatory, ParameterSetName = 'Verify')][string]$StateDirectory
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')
$head = & git -C $S0Root rev-parse HEAD
if ($LASTEXITCODE -or (& git -C $S0Root status --porcelain)) { throw 'Use a clean committed build.' }
$program = Join-Path $S0Root 'out\x64\Release\AutomationS1Tests.exe'
$binaryHash = (Get-FileHash -LiteralPath $program -Algorithm SHA256).Hash
$boot = ([DateTime](Get-CimInstance -ClassName Win32_OperatingSystem).LastBootUpTime).ToUniversalTime().ToString('o')
if ($Prepare) {
    $stamp = '{0:yyyyMMdd-HHmmss-fff}-{1}' -f [DateTime]::UtcNow, $PID
    $StateDirectory = Join-Path $S0Root "out\s3-restart\$stamp"
    $null = New-Item -ItemType Directory -Path $StateDirectory
    & $program restart-prepare $StateDirectory
    if ($LASTEXITCODE) { throw 'Synthetic restart preparation failed.' }
    [ordered]@{gitHead = $head; binaryHash = $binaryHash; priorBoot = $boot} |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $StateDirectory 'before.json') -Encoding UTF8
    Write-Host "Restart evidence directory $StateDirectory"
    exit 0
}

$path = (Resolve-Path -LiteralPath $StateDirectory).Path
$preparation = Get-Content -LiteralPath (Join-Path $path 'before.json') -Raw | ConvertFrom-Json
$status = 'NOT_RUN'
$detail = 'Windows has not restarted since preparation.'
if ($preparation.gitHead -ne $head -or $preparation.binaryHash -ne $binaryHash) {
    $status = 'FAIL'
    $detail = 'Source or test program changed since restart preparation.'
} elseif ($preparation.priorBoot -ne $boot) {
    & $program restart-verify $path
    $status = if ($LASTEXITCODE -eq 0) { 'PASS' } else { 'FAIL' }
    $detail = if ($status -eq 'PASS') {
        'Different Windows boot observed; unknown action and queued task recovered without replay.'
    } else { 'Task recovery did not pass after the distinct Windows boot.' }
}
[ordered]@{name = 'windows-restart'; gitHead = $head; status = $status; detail = $detail
    priorBoot = $preparation.priorBoot; currentBoot = $boot; binaryHash = $binaryHash} |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $path 'restart-report.json') -Encoding UTF8
Write-Host "$status $detail"
if ($status -eq 'FAIL') { exit 1 }
if ($status -eq 'NOT_RUN') { exit 2 }
