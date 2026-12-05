param(
    [Parameter(Mandatory)][string] $Dll,
    [Parameter(Mandatory)][string] $ImportLibrary,
    [string] $Dumpbin
)

$ErrorActionPreference = 'Stop'
if (-not $Dumpbin) {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $findDumpbin = @('-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
        '-find', 'VC\Tools\MSVC\**\bin\Hostx64\x64\dumpbin.exe')
    $Dumpbin = & $vswhere @findDumpbin | Select-Object -First 1
}
if (-not $Dumpbin) { throw 'MSVC dumpbin was not found' }

$exports = & $Dumpbin /nologo /exports (Resolve-Path -LiteralPath $Dll).Path
if ($LASTEXITCODE -ne 0) { throw "dumpbin could not read the DLL ($LASTEXITCODE)" }
$exports = foreach ($line in $exports) {
    if ($line -match '^\s*(\d+)\s+[\dA-F]+\s+[\dA-F]+\s+(\S+)') {
        [pscustomobject]@{ Ordinal = [int]$Matches[1]; Name = $Matches[2] }
    }
}

$manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'AseApi-abi2.exports.txt')
foreach ($entry in $manifest) {
    if ($entry -match '^(\d+) (.+)$') {
        $ordinal = [int]$Matches[1]
        $name = $Matches[2]
        if (-not ($exports | Where-Object { $_.Ordinal -eq $ordinal -and $_.Name -ceq $name })) {
            throw "Expected version.dll proxy export $name at ordinal $ordinal"
        }
    }
}
$expected = $manifest -replace '^\d+ ', ''
$importMembers = & $Dumpbin /nologo /linkermember:1 (Resolve-Path -LiteralPath $ImportLibrary).Path
if ($LASTEXITCODE -ne 0) { throw "dumpbin could not read the import library ($LASTEXITCODE)" }
$imports = foreach ($line in $importMembers) {
    if ($line -match '^\s*[\dA-F]+\s+__imp_(\S+)\s*$') { $Matches[1] }
}

foreach ($binary in @{ Dll = $exports.Name; ImportLibrary = $imports }.GetEnumerator()) {
    $actual = @($binary.Value | Where-Object { $_ })
    if ($actual.Count -ne $expected.Count) {
        throw "$($binary.Key) has $($actual.Count) import names (expected $($expected.Count))"
    }
    $difference = Compare-Object -ReferenceObject $expected -DifferenceObject $actual -CaseSensitive
    if ($difference) {
        $difference | Format-Table -AutoSize
        throw "$($binary.Key) differs from the AseApi ABI 2 export manifest"
    }
}

Write-Output "Verified $($expected.Count) names in the DLL and import library, including 17 fixed proxy ordinals."
