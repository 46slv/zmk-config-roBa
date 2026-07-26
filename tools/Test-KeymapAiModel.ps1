[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$modelPath = Join-Path $repositoryRoot 'keymap\ai-keymap-model.yaml'
$keymapPath = Join-Path $repositoryRoot 'config\roBa.keymap'

if (-not (Test-Path -LiteralPath $modelPath)) {
    throw "AI keymap model not found: $modelPath"
}

if (-not (Test-Path -LiteralPath $keymapPath)) {
    throw "ZMK keymap not found: $keymapPath"
}

$modelText = Get-Content -LiteralPath $modelPath -Raw
$match = [regex]::Match(
    $modelText,
    '(?m)^\s{2}sha256:\s*([0-9a-fA-F]{64})\s*$'
)

if (-not $match.Success) {
    throw 'source.sha256 is missing or invalid in the AI keymap model.'
}

$expectedHash = $match.Groups[1].Value.ToLowerInvariant()
$actualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $keymapPath).Hash.ToLowerInvariant()

$layerCount = [regex]::Matches($modelText, '(?m)^\s{2}- \{id: \d+, name: ').Count
$comboCount = [regex]::Matches($modelText, '(?m)^\s{2}- \{id: [^,]+, positions: ').Count
$dualRoleCount = [regex]::Matches($modelText, '(?m)^\s{2}- id: (default|numpad)_').Count

if ($layerCount -ne 12) {
    throw "AI keymap model layer inventory is invalid: expected 12, found $layerCount."
}

if ($comboCount -ne 17) {
    throw "AI keymap model combo inventory is invalid: expected 17, found $comboCount."
}

if ($dualRoleCount -ne 6) {
    throw "AI keymap model dual-role inventory is invalid: expected 6, found $dualRoleCount."
}

if ($expectedHash -ne $actualHash) {
    Write-Error @"
AI keymap model is stale.
Expected: $expectedHash
Actual:   $actualHash
Inspect config/roBa.keymap changes, update the semantic model and related docs,
then replace source.sha256 with the new verified hash.
"@
    exit 1
}

Write-Host "AI keymap model is current: $actualHash"
Write-Host "Inventory OK: $layerCount layers, $comboCount combos, $dualRoleCount dual-role keys"
