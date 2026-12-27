$S0Root = Split-Path -Parent $PSScriptRoot
$S0Toolset = '14.44.35207'
$S0Sdk = '10.0.26100.0'

function Get-RequiredAcceptance($Results) {
    if (!$Results.Count) { return 'INCOMPLETE' }
    if ($Results | Where-Object Status -eq 'FAIL') { return 'FAIL' }
    if ($Results | Where-Object { $_.required -and $_.status -ne 'PASS' }) { return 'INCOMPLETE' }
    return 'PASS'
}

function Get-S0Tools {
    $programFilesX86 = [Environment]::GetFolderPath('ProgramFilesX86')
    $vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio Installer (vswhere) is missing.' }
    $instances = & $vswhere -products '*' -version '[17.0,18.0)' -utf8 -format json
    if ($LASTEXITCODE -ne 0) { throw 'vswhere failed.' }
    $instance = $instances | Out-String | ConvertFrom-Json | Where-Object {
        $vcBin = Join-Path $_.installationPath "VC\Tools\MSVC\$S0Toolset\bin\Hostx64"
        (Test-Path -LiteralPath (Join-Path $vcBin 'x86\cl.exe')) -and
        (Test-Path -LiteralPath (Join-Path $vcBin 'x64\cl.exe'))
    } | Select-Object -First 1
    if (!$instance) { throw "VS 2022 with MSVC $S0Toolset (x86 and x64) is required." }
    $sdkRegistry = 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots'
    $sdkRoot = (Get-ItemProperty -LiteralPath $sdkRegistry -Name KitsRoot10 -ErrorAction Stop).KitsRoot10
    $bin = Join-Path $instance.installationPath "VC\Tools\MSVC\$S0Toolset\bin\Hostx64"
    $dumpbin = Join-Path $bin 'x64\dumpbin.exe'
    foreach ($path in @($dumpbin, (Join-Path $sdkRoot "Include\$S0Sdk\um\UIAutomation.h"),
        (Join-Path $sdkRoot "Lib\$S0Sdk\um\x86\kernel32.lib"),
        (Join-Path $sdkRoot "Lib\$S0Sdk\um\x64\kernel32.lib"),
        (Join-Path $sdkRoot "Lib\$S0Sdk\ucrt\x86\libucrt.lib"),
        (Join-Path $sdkRoot "Lib\$S0Sdk\ucrt\x64\libucrt.lib"),
        (Join-Path $sdkRoot "bin\$S0Sdk\x64\rc.exe"))) {
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Required toolchain file missing: $path" }
    }
    [pscustomobject]@{
        CMake = (Get-Command cmake.exe -ErrorAction Stop).Source
        Git = (Get-Command git.exe -ErrorAction Stop).Source
        VS = $instance.installationPath
        VSVersion = $instance.installationVersion
        Toolset = $S0Toolset
        CompilerX86 = (Get-Item -LiteralPath (Join-Path $bin 'x86\cl.exe')).VersionInfo.FileVersion
        CompilerX64 = (Get-Item -LiteralPath (Join-Path $bin 'x64\cl.exe')).VersionInfo.FileVersion
        SDK = $S0Sdk
        Dumpbin = $dumpbin
    }
}

function Invoke-S0Build {
    param(
        [Parameter(Mandatory)][ValidateSet('x86', 'x64')][string]$Architecture,
        [Parameter(Mandatory)][ValidateSet('Debug', 'Release')][string]$Configuration,
        [ValidateRange(1, 2)][int]$Jobs = 2
    )
    $tools = Get-S0Tools
    $platform = if ($Architecture -eq 'x86') { 'Win32' } else { 'x64' }
    $build = Join-Path $S0Root "out\$Architecture"
    $arguments = @('-S', $S0Root, '-B', $build, '-G', 'Visual Studio 17 2022',
        '-A', "$platform,version=$($tools.SDK)", '-T', "v143,host=x64,version=$($tools.Toolset)",
        "-DCMAKE_GENERATOR_INSTANCE=$($tools.VS)")
    & $tools.CMake @arguments
    if ($LASTEXITCODE -ne 0) { throw "Configure failed ($Architecture)." }
    & $tools.CMake --build $build --config $Configuration --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw "Build failed ($Architecture $Configuration)." }
}
