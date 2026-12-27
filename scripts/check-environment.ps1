[CmdletBinding()]
param([switch]$AsJson)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 's0-common.ps1')

$tools = Get-S0Tools
$windows = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$cmakeVersion = & $tools.CMake --version
if ($LASTEXITCODE -ne 0) { throw 'cmake --version failed.' }
if ($cmakeVersion[0] -notmatch '^cmake version (\d+\.\d+(?:\.\d+)?)' -or
    [version]$Matches[1] -lt [version]'3.27') {
    throw 'CMake 3.27 or newer is required to select the SDK explicitly.'
}
$gitVersion = & $tools.Git --version
if ($LASTEXITCODE -ne 0) { throw 'git --version failed.' }
$os = $null
$hardwareReason = $null
try { $os = Get-CimInstance Win32_OperatingSystem -ErrorAction Stop }
catch { $hardwareReason = $_.Exception.Message }

$environment = [pscustomobject]@{
    Windows = if ($os) { $os.Caption } else { $windows.ProductName }
    DisplayVersion = $windows.DisplayVersion
    Build = "$($windows.CurrentBuild).$($windows.UBR)"
    Architecture = $env:PROCESSOR_ARCHITEW6432
    VisibleMemoryGiB = if ($os) { [Math]::Round($os.TotalVisibleMemorySize / 1MB, 2) } else { $null }
    HardwareQueryReason = $hardwareReason
    PowerShell = $PSVersionTable.PSVersion.ToString()
    VSBuildTools = $tools.VSVersion
    Toolset = $tools.Toolset
    CompilerX86 = $tools.CompilerX86
    CompilerX64 = $tools.CompilerX64
    SDK = $tools.SDK
    CMake = $cmakeVersion[0]
    Git = $gitVersion
    CompilerFileCheck = 'x86 and x64 present; actual builds are reported separately'
}
if (!$environment.Architecture) { $environment.Architecture = $env:PROCESSOR_ARCHITECTURE }
if ($AsJson) { $environment | ConvertTo-Json }
else { $environment }
