function Get-S0Imports {
    param([string[]]$Lines)

    $imports = @{}
    $reading = $false
    $dll = $null
    foreach ($line in $Lines) {
        if ($line -match '^\s*Section contains the following imports:') {
            $reading = $true
            continue
        }
        if (!$reading) { continue }
        if ($line -match '^SECTION HEADER|^\s*Summary\s*$') { break }
        if ($line -match '^\s+([\w.-]+\.dll)\s*$') {
            $dll = $Matches[1].ToLowerInvariant()
            $imports[$dll] = New-Object 'System.Collections.Generic.List[string]'
        } elseif (!$line.Trim()) {
            continue
        } elseif ($line -match 'Import (Address|Name) Table| time date stamp| Index of first forwarder reference') {
            continue
        } elseif ($dll -and $line -match '^\s+Ordinal\s+(\d+)\s*$') {
            $imports[$dll].Add("#$($Matches[1])")
        } elseif ($dll -and $line -cmatch '^\s+[0-9A-F]+\s+(\S+)\s*$') {
            $imports[$dll].Add($Matches[1])
        } else {
            throw "Unrecognized DUMPBIN import row: $line"
        }
    }
    if (!$imports.Count) { throw 'DUMPBIN import table is missing or empty.' }
    return $imports
}

function Test-S0Imports {
    param([string]$Dumpbin, [string]$Image, [string]$Architecture, [string]$Log)

    $lines = & $Dumpbin /headers /imports /dependents $Image
    $code = $LASTEXITCODE
    $lines | Set-Content -LiteralPath $Log -Encoding UTF8
    if ($code -ne 0) { throw "DUMPBIN failed with exit code $code." }
    $machine = if ($Architecture -eq 'x86') { '14C' } else { '8664' }
    $machineMatches = $lines -match "^\s*$machine machine \("
    $subsystemMatches = $lines -match '^\s*6\.01 subsystem version'
    $osMatches = $lines -match '^\s*6\.01 operating system version'
    if (!$machineMatches -or !$subsystemMatches -or !$osMatches) {
        throw "Expected $Architecture PE with OS and subsystem version 6.01."
    }
    if (!($lines -match '^\s*0\s+\[\s*0\]\s+RVA \[size\] of Delay Import Directory')) {
        throw 'Unexpected delay-load imports.'
    }
    if (Get-ChildItem -LiteralPath (Split-Path -Parent $Image) -Filter *.dll -File) {
        throw 'Unexpected DLL next to the S0 executables; its dependencies require review.'
    }
    $imports = Get-S0Imports $lines
    $approved = Import-PowerShellDataFile -LiteralPath (Join-Path $S0Root 'cmake\win7-imports.psd1')
    $unknown = @(
        foreach ($dll in ($imports.Keys | Sort-Object)) {
            if (!$approved.ContainsKey($dll)) {
                $dll
                continue
            }
            if (!$imports[$dll].Count) { throw "Empty import list for $dll." }
            foreach ($symbol in $imports[$dll]) {
                if (($approved[$dll] -split '\s+') -cnotcontains $symbol) { "$dll!$symbol" }
            }
        }
    )
    if ($unknown.Count) { throw ('Unreviewed imports: ' + ($unknown -join ', ')) }
    $symbols = ($imports.Values | ForEach-Object Count | Measure-Object -Sum).Sum
    "$symbols imports from $($imports.Count) Windows inbox DLLs; no delay imports or adjacent DLLs."
}
