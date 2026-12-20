param(
    [Parameter(Mandatory=$true)][string]$Manifest,
    [Parameter(Mandatory=$true)][ValidateSet("R", "L")][string]$Side,
    [switch]$ConfirmedAlreadyFlashed,
    [string]$RecordPath = (Join-Path $env:LOCALAPPDATA "RoBaStatus\last-flashed.json")
)

$ErrorActionPreference = "Stop"
if (-not $ConfirmedAlreadyFlashed) {
    throw "Use this only AFTER personally flashing the listed UF2; pass -ConfirmedAlreadyFlashed to record that manual action."
}
$manifestFile = Get-Item -LiteralPath $Manifest
$m = Get-Content -LiteralPath $manifestFile.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
$entry = $m.sides.$Side
if ($m.schema -ne "roba-firmware-pair/v1" -or
    $m.git_commit -cnotmatch '^[0-9a-f]{40}$' -or $m.build_id -cnotmatch '^[0-9a-f]{16}$' -or
    $entry.file -cne ("roBa_{0}-{1}.uf2" -f $Side, $m.build_id) -or
    $entry.sha256 -cnotmatch '^[0-9a-f]{64}$') {
    throw "Not a matching roBa build-pair manifest for $Side."
}
$uf2 = Join-Path $manifestFile.DirectoryName $entry.file
$expected = $entry.sha256.ToLowerInvariant()
if ((Get-FileHash -LiteralPath $uf2 -Algorithm SHA256).Hash.ToLowerInvariant() -cne $expected) {
    throw "The selected UF2 no longer matches the SHA-256 in the manifest."
}

$recordFile = [IO.Path]::GetFullPath($RecordPath)
$parent = [IO.Path]::GetDirectoryName($recordFile)
[IO.Directory]::CreateDirectory($parent) | Out-Null
$record = [ordered]@{ schema = "roba-flash-record/v1" }
if (Test-Path -LiteralPath $recordFile) {
    $before = Get-Content -LiteralPath $recordFile -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($before.schema -ne $record.schema) { throw "Unknown existing record format; preserve the file and do not replace it." }
    foreach ($key in @("R","L")) {
        if ($before.PSObject.Properties[$key]) { $record[$key] = $before.$key }
    }
}
$record[$Side] = [ordered]@{
    build_id = $m.build_id
    git_commit = $m.git_commit
    uf2_sha256 = $expected
    recorded_utc = [DateTimeOffset]::UtcNow.ToString("o")
    file = $entry.file
    run_url = $m.run_url
}
$tempFile = Join-Path $parent ([IO.Path]::GetRandomFileName())
try {
    [IO.File]::WriteAllText($tempFile, ($record | ConvertTo-Json -Depth 6), (New-Object Text.UTF8Encoding($false)))
    if ([IO.File]::Exists($recordFile)) {
        [IO.File]::Replace($tempFile, $recordFile, ($recordFile + ".bak"))
    } else {
        [IO.File]::Move($tempFile, $recordFile)
    }
} finally {
    if ([IO.File]::Exists($tempFile)) { [IO.File]::Delete($tempFile) }
}
Write-Output "Manual record only: $Side $($m.build_id). This script did not contact the device."
