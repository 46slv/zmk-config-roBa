#Requires -Version 5.1
<#
.SYNOPSIS
    Offline tests for windows\Flash-RoBaUf2.ps1.

.DESCRIPTION
    Exercises only -ValidateOnly / argument-validation paths with synthetic
    UF2 files and manifests. It never opens a COM port, UF2 drive or HID
    device. Each case runs Flash-RoBaUf2.ps1 as a child process so its exit
    code and messages are checked exactly as a user would see them.

    By default the same PowerShell executable family as the current host is
    used (powershell.exe under Windows PowerShell 5.1, pwsh.exe under
    PowerShell 7). Pass -PowerShellExe to test a specific host.
#>
[CmdletBinding()]
param(
    [string]$PowerShellExe,
    [string]$WorkDir,
    [switch]$KeepArtifacts
)

$ErrorActionPreference = 'Stop'

$script:FlashScript = Join-Path $PSScriptRoot 'Flash-RoBaUf2.ps1'
if (-not (Test-Path -LiteralPath $script:FlashScript -PathType Leaf)) {
    throw "Flash-RoBaUf2.ps1 not found next to this test script: $script:FlashScript"
}

if (-not $PowerShellExe) {
    $candidate = Join-Path $PSHOME 'powershell.exe'
    if (Test-Path -LiteralPath $candidate) {
        $PowerShellExe = $candidate
    } else {
        $candidate = Join-Path $PSHOME 'pwsh.exe'
        if (Test-Path -LiteralPath $candidate) {
            $PowerShellExe = $candidate
        } else {
            $PowerShellExe = 'pwsh.exe'
        }
    }
}

$createdTemp = $false
if (-not $WorkDir) {
    $WorkDir = Join-Path $env:TEMP ('roba-flasher-test-' + [Guid]::NewGuid().ToString('N'))
    $createdTemp = $true
}
if (-not (Test-Path -LiteralPath $WorkDir)) {
    [IO.Directory]::CreateDirectory($WorkDir) | Out-Null
}
$WorkDir = (Resolve-Path -LiteralPath $WorkDir).Path

$script:Passed = 0
$script:Failed = 0
$script:Results = @()

function Invoke-FlashCase {
    param(
        [string]$Name,
        [string[]]$Arguments,
        [int]$ExpectedExit
    )
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $PowerShellExe -NoProfile -ExecutionPolicy Bypass -File $script:FlashScript @Arguments 2>&1 | Out-String
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    $ok = ($code -eq $ExpectedExit)
    if ($ok) {
        $script:Passed++
        Write-Host "[PASS] $Name (exit $code)"
    } else {
        $script:Failed++
        Write-Host "[FAIL] $Name (exit $code, expected $ExpectedExit)"
        Write-Host $output
    }
    $script:Results += [pscustomobject]@{
        Name = $Name
        Exit = $code
        Expected = $ExpectedExit
        Ok = $ok
        Output = $output
    }
}

$MAGIC0 = [Convert]::ToUInt32('0A324655', 16)
$MAGIC1 = [Convert]::ToUInt32('9E5D5157', 16)
$END_MAGIC = [Convert]::ToUInt32('0AB16F30', 16)
$FAMILY_NRF52840 = [Convert]::ToUInt32('ADA52840', 16)
$FLAG_FAMILY_ID = [Convert]::ToUInt32('00002000', 16)

function New-ValidUf2 {
    param([int]$BlockCount, [byte]$Seed)
    $data = New-Object byte[] (512 * $BlockCount)
    for ($i = 0; $i -lt $BlockCount; $i++) {
        $off = $i * 512
        $fields = @(
            $MAGIC0,
            $MAGIC1,
            $FLAG_FAMILY_ID,
            [uint32](0x27000 + 256 * $i),
            [uint32]256,
            [uint32]$i,
            [uint32]$BlockCount,
            $FAMILY_NRF52840
        )
        for ($f = 0; $f -lt $fields.Count; $f++) {
            $buf = [BitConverter]::GetBytes([uint32]$fields[$f])
            [Array]::Copy($buf, 0, $data, $off + 4 * $f, 4)
        }
        for ($p = 0; $p -lt 256; $p++) {
            $data[$off + 32 + $p] = [byte](($Seed + $i + $p) % 251)
        }
        $endBuf = [BitConverter]::GetBytes($END_MAGIC)
        [Array]::Copy($endBuf, 0, $data, $off + 508, 4)
    }
    return ,$data
}

function Get-Sha256Hex {
    param([byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $hash = $sha.ComputeHash($Bytes)
    } finally {
        $sha.Dispose()
    }
    return ([BitConverter]::ToString($hash).Replace('-', '').ToLowerInvariant())
}

function Write-BytesFile {
    param([string]$Path, [byte[]]$Bytes)
    [IO.File]::WriteAllBytes($Path, $Bytes)
}

function Write-ManifestFile {
    param([string]$Path, $Object)
    $json = $Object | ConvertTo-Json -Depth 6
    [IO.File]::WriteAllText($Path, $json, (New-Object Text.UTF8Encoding($false)))
}

function New-ManifestObject {
    param(
        [string]$Schema = 'roba-firmware-pair/v1',
        [string]$BuildId,
        [string]$Commit,
        [string]$RFile,
        [string]$RSha256,
        [long]$RBytes,
        [string]$LFile,
        [string]$LSha256,
        [long]$LBytes,
        [switch]$OmitLeft
    )
    $sides = [ordered]@{}
    $sides['R'] = [pscustomobject]@{ file = $RFile; sha256 = $RSha256; bytes = $RBytes }
    if (-not $OmitLeft) {
        $sides['L'] = [pscustomobject]@{ file = $LFile; sha256 = $LSha256; bytes = $LBytes }
    }
    return [pscustomobject]@{
        schema = $Schema
        git_commit = $Commit
        build_set = 'gha-local-test-1'
        build_id = $BuildId
        run_url = 'https://github.com/46slv/zmk-config-roBa/actions/runs/0'
        sides = [pscustomobject]$sides
    }
}

function Set-UInt32 {
    param([byte[]]$Bytes, [int]$Offset, [uint32]$Value)
    $buf = [BitConverter]::GetBytes($Value)
    [Array]::Copy($buf, 0, $Bytes, $Offset, 4)
}

$exitFailures = 0
try {
    # --------------------------------------------------------- syntax check
    $parseTokens = $null
    $parseErrors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($script:FlashScript, [ref]$parseTokens, [ref]$parseErrors)
    if ($parseErrors.Count -gt 0) {
        Write-Host "[FAIL] PowerShell parser reported $($parseErrors.Count) error(s)"
        foreach ($err in $parseErrors) {
            Write-Host ("  line {0}: {1}" -f $err.Extent.StartLineNumber, $err.Message)
        }
        $exitFailures++
    } else {
        Write-Host "[PASS] PowerShell parser accepted Flash-RoBaUf2.ps1 ($($parseTokens.Count) tokens)"
    }

    $flashText = [IO.File]::ReadAllText($script:FlashScript)

    # --------------------------------------------- new flasher bugfix checks
    $expectedBoardIds = @(
        'Seeed_XIAO_nRF52840_Sense',
        'Seeed_XIAO_nRF52840',
        'nRF52840-SeeedXiao-v1',
        'nRF52840-SeeedXiaoSense-v1'
    )
    $boardDefault = $null
    $boardParam = $ast.ParamBlock.Parameters | Where-Object {
        $_.Name.VariablePath.UserPath -eq 'ExpectedBoardId'
    } | Select-Object -First 1
    if ($null -ne $boardParam -and $null -ne $boardParam.DefaultValue) {
        try {
            $boardDefault = @(& ([scriptblock]::Create($boardParam.DefaultValue.Extent.Text)))
        } catch {
            $boardDefault = $null
        }
    }
    $missingBoardIds = @()
    if ($null -eq $boardDefault) {
        $missingBoardIds = $expectedBoardIds
    } else {
        foreach ($id in $expectedBoardIds) {
            if ($boardDefault -notcontains $id) { $missingBoardIds += $id }
        }
    }
    if ($missingBoardIds.Count -gt 0) {
        Write-Host "[FAIL] ExpectedBoardId defaults missing factory Seeed board IDs: $($missingBoardIds -join ', ')"
        $exitFailures++
    } else {
        Write-Host "[PASS] ExpectedBoardId default includes all four factory Seeed board IDs"
    }

    if ($flashText -match 'Get-FileHash') {
        Write-Host "[FAIL] Flash-RoBaUf2.ps1 still references Get-FileHash (module auto-load dependency)"
        $exitFailures++
    } elseif ($flashText -notmatch '\[System\.Security\.Cryptography\.SHA256\]::Create\(\)') {
        Write-Host "[FAIL] Flash-RoBaUf2.ps1 does not use .NET SHA256 helper"
        $exitFailures++
    } else {
        Write-Host "[PASS] SHA-256 uses .NET cryptography directly (no Get-FileHash dependency)"
    }

    $hasTargetRootJoinPath = $flashText -match 'Join-Path\s+\$target\.Root'
    $hasCombineInfo = $flashText -match '\[IO\.Path\]::Combine\(\$target\.Root,\s*''INFO_UF2\.TXT''\)'
    $hasSafeTestPath = $flashText -match 'Test-Path -LiteralPath \$infoPath'
    $hasTryAroundTestPath = $flashText -match 'try\s*\{\s*\$stillThere = Test-Path -LiteralPath \$infoPath\s*\}\s*catch\s*\{\s*\$stillThere = \$false\s*\}'
    if ($hasTargetRootJoinPath -or -not $hasCombineInfo -or -not $hasSafeTestPath -or -not $hasTryAroundTestPath) {
        Write-Host "[FAIL] Drive disappearance check does not use [IO.Path]::Combine + try/catch-safe Test-Path"
        Write-Host ("       JoinPathTargetRoot={0} CombineInfo={1} SafeTestPath={2} TryCatch={3}" -f $hasTargetRootJoinPath, $hasCombineInfo, $hasSafeTestPath, $hasTryAroundTestPath)
        $exitFailures++
    } else {
        Write-Host "[PASS] Drive disappearance check avoids Join-Path on removed USB volume and wraps Test-Path in try/catch"
    }

    # ------------------------------------------------------------ fixtures
    $buildId = '0123456789abcdef'
    $commit = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'
    $rUf2 = Join-Path $WorkDir "roBa_R-$buildId.uf2"
    $lUf2 = Join-Path $WorkDir "roBa_L-$buildId.uf2"
    $rBytes = New-ValidUf2 -BlockCount 2 -Seed 0x52
    $lBytes = New-ValidUf2 -BlockCount 2 -Seed 0x4C
    Write-BytesFile -Path $rUf2 -Bytes $rBytes
    Write-BytesFile -Path $lUf2 -Bytes $lBytes
    $rSha = Get-Sha256Hex -Bytes $rBytes
    $lSha = Get-Sha256Hex -Bytes $lBytes

    $manifestPath = Join-Path $WorkDir 'manifest.json'
    $manifest = New-ManifestObject -BuildId $buildId -Commit $commit -RFile "roBa_R-$buildId.uf2" -RSha256 $rSha -RBytes $rBytes.Length -LFile "roBa_L-$buildId.uf2" -LSha256 $lSha -LBytes $lBytes.Length
    Write-ManifestFile -Path $manifestPath -Object $manifest

    $badFamilyPath = Join-Path $WorkDir 'bad-family.uf2'
    $badFamily = [byte[]]$rBytes.Clone()
    Set-UInt32 -Bytes $badFamily -Offset 28 -Value ([Convert]::ToUInt32('12345678', 16))
    Write-BytesFile -Path $badFamilyPath -Bytes $badFamily

    $badMagic0Path = Join-Path $WorkDir 'bad-magic0.uf2'
    $badMagic0 = [byte[]]$rBytes.Clone()
    Set-UInt32 -Bytes $badMagic0 -Offset 0 -Value ([uint32]0)
    Write-BytesFile -Path $badMagic0Path -Bytes $badMagic0

    $badMagic1Path = Join-Path $WorkDir 'bad-magic1.uf2'
    $badMagic1 = [byte[]]$rBytes.Clone()
    Set-UInt32 -Bytes $badMagic1 -Offset 4 -Value ([uint32]0)
    Write-BytesFile -Path $badMagic1Path -Bytes $badMagic1

    $badEndPath = Join-Path $WorkDir 'bad-end.uf2'
    $badEnd = [byte[]]$rBytes.Clone()
    Set-UInt32 -Bytes $badEnd -Offset 508 -Value ([uint32]0)
    Write-BytesFile -Path $badEndPath -Bytes $badEnd

    $truncatedPath = Join-Path $WorkDir 'truncated.uf2'
    $truncated = New-Object byte[] ($rBytes.Length - 1)
    [Array]::Copy($rBytes, 0, $truncated, 0, $truncated.Length)
    Write-BytesFile -Path $truncatedPath -Bytes $truncated

    $settingsResetPath = Join-Path $WorkDir 'settings_reset-seeeduino_xiao_ble-zmk.uf2'
    Write-BytesFile -Path $settingsResetPath -Bytes $rBytes

    $badShaManifestPath = Join-Path $WorkDir 'manifest-bad-sha.json'
    $badShaManifest = New-ManifestObject -BuildId $buildId -Commit $commit -RFile "roBa_R-$buildId.uf2" -RSha256 ('0' * 64) -RBytes $rBytes.Length -LFile "roBa_L-$buildId.uf2" -LSha256 $lSha -LBytes $lBytes.Length
    Write-ManifestFile -Path $badShaManifestPath -Object $badShaManifest

    $badSchemaManifestPath = Join-Path $WorkDir 'manifest-bad-schema.json'
    $badSchemaManifest = New-ManifestObject -Schema 'roba-firmware-pair/v2' -BuildId $buildId -Commit $commit -RFile "roBa_R-$buildId.uf2" -RSha256 $rSha -RBytes $rBytes.Length -LFile "roBa_L-$buildId.uf2" -LSha256 $lSha -LBytes $lBytes.Length
    Write-ManifestFile -Path $badSchemaManifestPath -Object $badSchemaManifest

    $sizeManifestPath = Join-Path $WorkDir 'manifest-bad-size.json'
    $sizeManifest = New-ManifestObject -BuildId $buildId -Commit $commit -RFile "roBa_R-$buildId.uf2" -RSha256 $rSha -RBytes ($rBytes.Length + 512) -LFile "roBa_L-$buildId.uf2" -LSha256 $lSha -LBytes $lBytes.Length
    Write-ManifestFile -Path $sizeManifestPath -Object $sizeManifest

    $settingsManifestPath = Join-Path $WorkDir 'manifest-settings-reset.json'
    $settingsManifest = New-ManifestObject -BuildId $buildId -Commit $commit -RFile 'settings_reset-seeeduino_xiao_ble-zmk.uf2' -RSha256 $rSha -RBytes $rBytes.Length -LFile "roBa_L-$buildId.uf2" -LSha256 $lSha -LBytes $lBytes.Length
    Write-ManifestFile -Path $settingsManifestPath -Object $settingsManifest

    $missingSideManifestPath = Join-Path $WorkDir 'manifest-missing-side.json'
    $missingSideManifest = New-ManifestObject -BuildId $buildId -Commit $commit -RFile "roBa_R-$buildId.uf2" -RSha256 $rSha -RBytes $rBytes.Length -LFile '' -LSha256 '' -LBytes 0 -OmitLeft
    Write-ManifestFile -Path $missingSideManifestPath -Object $missingSideManifest

    $badNameManifestPath = Join-Path $WorkDir 'manifest-bad-name.json'
    $badNameManifest = New-ManifestObject -BuildId $buildId -Commit $commit -RFile 'roBa_R-deadbeefdeadbeef.uf2' -RSha256 $rSha -RBytes $rBytes.Length -LFile "roBa_L-$buildId.uf2" -LSha256 $lSha -LBytes $lBytes.Length
    Write-ManifestFile -Path $badNameManifestPath -Object $badNameManifest

    $invalidJsonPath = Join-Path $WorkDir 'manifest-invalid-json.json'
    [IO.File]::WriteAllText($invalidJsonPath, '{ not valid json', (New-Object Text.UTF8Encoding($false)))

    # --------------------------------------------------------------- cases
    Invoke-FlashCase -Name 'valid manifest R -ValidateOnly' -Arguments @('-Manifest', $manifestPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 0
    Invoke-FlashCase -Name 'valid manifest L -ManualBootloader -ValidateOnly' -Arguments @('-Manifest', $manifestPath, '-Side', 'L', '-ManualBootloader', '-ValidateOnly') -ExpectedExit 0
    Invoke-FlashCase -Name 'manifest L without -ManualBootloader refused' -Arguments @('-Manifest', $manifestPath, '-Side', 'L', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'valid direct UF2 with expected sha/build id' -Arguments @('-Uf2', $rUf2, '-ExpectedSha256', $rSha, '-ExpectedBuildId', $buildId, '-ValidateOnly') -ExpectedExit 0
    Invoke-FlashCase -Name 'settings_reset file refused without -AllowSettingsReset' -Arguments @('-Uf2', $settingsResetPath, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'settings_reset file allowed with -AllowSettingsReset' -Arguments @('-Uf2', $settingsResetPath, '-AllowSettingsReset', '-ValidateOnly') -ExpectedExit 0
    Invoke-FlashCase -Name 'invalid UF2 family ID refused' -Arguments @('-Uf2', $badFamilyPath, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'corrupted UF2 magic0 refused' -Arguments @('-Uf2', $badMagic0Path, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'corrupted UF2 magic1 refused' -Arguments @('-Uf2', $badMagic1Path, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'corrupted UF2 end magic refused' -Arguments @('-Uf2', $badEndPath, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'truncated UF2 (not multiple of 512) refused' -Arguments @('-Uf2', $truncatedPath, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'direct SHA-256 mismatch refused' -Arguments @('-Uf2', $rUf2, '-ExpectedSha256', ('0' * 64), '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'manifest SHA-256 mismatch refused' -Arguments @('-Manifest', $badShaManifestPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'manifest size mismatch refused' -Arguments @('-Manifest', $sizeManifestPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'invalid manifest schema refused' -Arguments @('-Manifest', $badSchemaManifestPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'manifest settings_reset entry refused' -Arguments @('-Manifest', $settingsManifestPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'manifest missing side refused' -Arguments @('-Manifest', $missingSideManifestPath, '-Side', 'L', '-ManualBootloader', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'manifest wrong file name refused' -Arguments @('-Manifest', $badNameManifestPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'invalid manifest JSON refused' -Arguments @('-Manifest', $invalidJsonPath, '-Side', 'R', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'both -Manifest and -Uf2 refused' -Arguments @('-Manifest', $manifestPath, '-Side', 'R', '-Uf2', $rUf2, '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name 'malformed ExpectedSha256 refused' -Arguments @('-Uf2', $rUf2, '-ExpectedSha256', 'xyz', '-ValidateOnly') -ExpectedExit 2
    Invoke-FlashCase -Name '-RecordFlash with -ValidateOnly refused' -Arguments @('-Manifest', $manifestPath, '-Side', 'R', '-ValidateOnly', '-RecordFlash') -ExpectedExit 2
} finally {
    if ($createdTemp -and -not $KeepArtifacts) {
        try { Remove-Item -LiteralPath $WorkDir -Recurse -Force -ErrorAction SilentlyContinue } catch { }
    }
}

Write-Host ("Flashing script tests: {0} passed, {1} failed (host: {2})" -f $script:Passed, $script:Failed, $PowerShellExe)
if ($script:Failed -gt 0 -or $exitFailures -gt 0) {
    exit 1
}
exit 0
