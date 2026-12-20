#Requires -Version 5.1
<#
.SYNOPSIS
    Validate and safely flash one roBa UF2 from Windows.

.DESCRIPTION
    Input modes:
      * -Manifest <manifest.json> -Side R|L  (recommended)
        Reads file, bytes, sha256 and build_id from a roba-firmware-pair/v1
        manifest. Refuses settings_reset and an invalid schema. For -Side L,
        -ManualBootloader is required: roBa_L is a split peripheral with no
        USB CDC interface, so a 1200-baud touch would reach the right half
        and could write the left firmware to the right half.
      * -Uf2 <path> [-ExpectedSha256 ...] [-ExpectedBuildId ...]
        Direct file mode. A file name containing "settings_reset" is
        refused unless -AllowSettingsReset is passed.

    -ValidateOnly checks arguments, manifest, UF2 structure (512-byte blocks,
    UF2 magic, nRF52840 family ID 0xADA52840, payload size, size and SHA-256)
    and exits without opening any COM port, drive or HID device.

    Without -ManualBootloader the script requires that no matching XIAO UF2
    drive is already mounted, finds the single roBa USB CDC COM port
    (VID_1D50&PID_615E), sends a 9600-baud prime then a 1200-baud DTR-low
    touch, and waits for exactly one NEW matching UF2 drive whose
    INFO_UF2.TXT Board-ID is a Seeed XIAO nRF52840 (standard or Sense).
    With -ManualBootloader the COM port is never touched; exactly one
    already-mounted matching UF2 drive is used.

    The UF2 is written with FileStream in 512-byte blocks (no metadata copy).
    A Windows immediate-reset error (for example WinError 433) is accepted
    as success only when all blocks (or all but the final block) were
    written AND the UF2 drive disappeared. Early loss of the drive fails.

    After flashing, when -ExpectedBuildId is given (or a manifest is used),
    the script polls USB HID Feature Report ID 2 (UsagePage 0xFF60,
    Usage 0x01, VID_1D50&PID_615E) and checks the new build_id in bytes 2..9
    (R) or bytes 10..17 (L). Use -SkipVerifyBuildId to omit this check.
    The left build ID is reported by the right half over BLE, so verifying
    a left flash requires roBa_R to be connected by USB.

    -RecordFlash (manifest mode only) calls windows\Record-RoBaFlash.ps1 with
    -ConfirmedAlreadyFlashed after a successful write and build-ID check.

    Never run this while ZMK Studio or a serial monitor holds the COM port.

    Exit codes:
      0 success; 2 input/validation/safety refusal; 3 COM port lookup;
      4 COM port busy; 5 UF2 drive selection/timeout; 6 drive did not
      disappear; 7 incomplete write (drive disappeared early);
      8 build-ID verification failed; 9 flash record failed.
#>
[CmdletBinding()]
param(
    [string]$Manifest,
    [ValidateSet('R', 'L')][string]$Side,
    [string]$Uf2,
    [string]$Port,
    [switch]$ManualBootloader,
    [int]$TimeoutSec = 20,
    [string]$ExpectedSha256,
    [string]$ExpectedBuildId,
    [string[]]$ExpectedBoardId = @('Seeed_XIAO_nRF52840_Sense', 'Seeed_XIAO_nRF52840', 'nRF52840-SeeedXiao-v1', 'nRF52840-SeeedXiaoSense-v1'),
    [switch]$ValidateOnly,
    [switch]$AllowSettingsReset,
    [switch]$SkipVerifyBuildId,
    [int]$VerifyTimeoutSec = 30,
    [switch]$RecordFlash,
    [string]$RecordPath
)

$ErrorActionPreference = 'Stop'

function Fail([string]$Message, [int]$Code = 1) {
    [Console]::Error.WriteLine("ERROR: $Message")
    exit $Code
}

function Get-RoBaSha256Hex([byte[]]$Bytes) {
    # Use .NET directly so validation does not depend on PowerShell utility
    # cmdlet module auto-loading under PS5.1 or PS7.
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $hash = $sha.ComputeHash($Bytes)
    } finally {
        $sha.Dispose()
    }
    return ([BitConverter]::ToString($hash).Replace('-', '').ToLowerInvariant())
}

function Test-RoBaPathSafe([string]$Path) {
    # Accessing a vanished USB drive can throw in PS7 providers; treat any
    # error as "path is not present".
    try {
        return [bool](Test-Path -LiteralPath $Path)
    } catch {
        return $false
    }
}

# ------------------------------------------------------------ argument checks
$manifestMode = $false
if ($Manifest -and $Uf2) {
    Fail 'Specify either -Manifest or -Uf2, not both.' 2
}
if (-not $Manifest -and -not $Uf2) {
    Fail 'Specify -Manifest <manifest.json> -Side R|L, or -Uf2 <path>.' 2
}
if ($Manifest) {
    $manifestMode = $true
    if (-not $Side) {
        Fail '-Manifest requires -Side R or -Side L.' 2
    }
}
if ($RecordFlash) {
    if (-not $manifestMode) {
        Fail '-RecordFlash requires -Manifest and -Side.' 2
    }
    if ($ValidateOnly) {
        Fail '-RecordFlash cannot be combined with -ValidateOnly (nothing was flashed).' 2
    }
}
if ($TimeoutSec -lt 1) {
    Fail '-TimeoutSec must be at least 1.' 2
}
if ($VerifyTimeoutSec -lt 1) {
    Fail '-VerifyTimeoutSec must be at least 1.' 2
}
if ($ExpectedSha256) {
    $ExpectedSha256 = $ExpectedSha256.Trim().ToLowerInvariant()
    if ($ExpectedSha256 -notmatch '^[0-9a-f]{64}$') {
        Fail "ExpectedSha256 must be 64 hex characters (got '$ExpectedSha256')." 2
    }
}
if ($ExpectedBuildId) {
    $ExpectedBuildId = $ExpectedBuildId.Trim().ToLowerInvariant()
    if ($ExpectedBuildId -notmatch '^[0-9a-f]{16}$') {
        Fail "ExpectedBuildId must be 16 hex characters (got '$ExpectedBuildId')." 2
    }
}

$ExpectedBytes = $null
$VerifySide = $Side

# -------------------------------------------------------- manifest / file input
if ($manifestMode) {
    if (-not (Test-Path -LiteralPath $Manifest -PathType Leaf)) {
        Fail "Manifest file not found: $Manifest" 2
    }
    $manifestPath = (Resolve-Path -LiteralPath $Manifest).Path
    $manifestFile = Get-Item -LiteralPath $manifestPath
    try {
        $m = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    } catch {
        Fail "Manifest is not valid JSON: $($_.Exception.Message)" 2
    }
    if ($null -eq $m -or $m.schema -cne 'roba-firmware-pair/v1') {
        Fail "Unsupported or missing manifest schema (expected 'roba-firmware-pair/v1')." 2
    }
    if ($m.git_commit -cnotmatch '^[0-9a-f]{40}$') {
        Fail 'Manifest git_commit is invalid.' 2
    }
    if ($m.build_id -cnotmatch '^[0-9a-f]{16}$') {
        Fail 'Manifest build_id is invalid.' 2
    }
    if ($null -eq $m.sides) {
        Fail 'Manifest sides are missing.' 2
    }
    $entry = $null
    foreach ($prop in $m.sides.PSObject.Properties) {
        if ($prop.Name -ceq $Side) {
            $entry = $prop.Value
            break
        }
    }
    if ($null -eq $entry) {
        Fail "Manifest has no entry for side $Side." 2
    }
    $entryFile = [string]$entry.file
    if ($entryFile -match '(?i)settings_reset') {
        Fail "Refusing a manifest entry whose file name contains settings_reset ('$entryFile')." 2
    }
    if ($entryFile -cne ("roBa_{0}-{1}.uf2" -f $Side, $m.build_id)) {
        Fail "Manifest side $Side file name '$entryFile' does not match roBa_$Side-$($m.build_id).uf2." 2
    }
    if ($entry.sha256 -cnotmatch '^[0-9a-f]{64}$') {
        Fail "Manifest side $Side sha256 is invalid." 2
    }
    if ($null -eq $entry.bytes) {
        Fail "Manifest side $Side bytes is missing." 2
    }
    $entryBytesText = [string]$entry.bytes
    if ($entryBytesText -notmatch '^[0-9]+$') {
        Fail "Manifest side $Side bytes is invalid." 2
    }
    $ExpectedBytes = [long]$entryBytesText
    if ($ExpectedBytes -le 0) {
        Fail "Manifest side $Side bytes must be positive." 2
    }
    $ExpectedSha256 = $entry.sha256.ToLowerInvariant()
    $ExpectedBuildId = $m.build_id.ToLowerInvariant()
    $uf2Path = Join-Path $manifestFile.DirectoryName $entryFile
    if (-not (Test-Path -LiteralPath $uf2Path -PathType Leaf)) {
        Fail "UF2 listed by manifest not found: $uf2Path" 2
    }
    if ($Side -eq 'L' -and -not $ManualBootloader) {
        Fail 'Refusing to flash the left half without -ManualBootloader: roBa_L is a split peripheral with no USB CDC interface, so a 1200-baud touch would target the right half and could write the left firmware onto the right half. Put the left half into its UF2 bootloader manually (reset twice, or hold its &bootloader key and connect USB), then rerun with -ManualBootloader.' 2
    }
} else {
    if (-not (Test-Path -LiteralPath $Uf2 -PathType Leaf)) {
        Fail "UF2 file not found: $Uf2" 2
    }
    $uf2Path = (Resolve-Path -LiteralPath $Uf2).Path
    $leaf = [IO.Path]::GetFileName($uf2Path)
    if ($leaf -match '(?i)settings_reset' -and -not $AllowSettingsReset) {
        Fail "Refusing to flash '$leaf' because its name contains settings_reset. Pass -AllowSettingsReset explicitly if that is really intended." 2
    }
}
$uf2Path = (Resolve-Path -LiteralPath $uf2Path).Path

# ---------------------------------------------------------------- UF2 checks
try {
    $bytes = [IO.File]::ReadAllBytes($uf2Path)
} catch {
    Fail "Cannot read UF2 file '$uf2Path': $($_.Exception.Message)" 2
}
$len = $bytes.Length
if ($null -ne $ExpectedBytes -and $len -ne $ExpectedBytes) {
    Fail "UF2 size mismatch: file is $len bytes, expected $ExpectedBytes bytes." 2
}
if ($len -lt 512 -or ($len % 512) -ne 0) {
    Fail "UF2 length must be a non-zero multiple of 512 (got $len)." 2
}

$UF2_MAGIC0 = [Convert]::ToUInt32('0A324655', 16)
$UF2_MAGIC1 = [Convert]::ToUInt32('9E5D5157', 16)
$UF2_MAGIC_END = [Convert]::ToUInt32('0AB16F30', 16)
$UF2_FAMILY_NRF52840 = [Convert]::ToUInt32('ADA52840', 16)
$UF2_FLAG_FAMILY_ID = [Convert]::ToUInt32('00002000', 16)

for ($off = 0; $off -lt $len; $off += 512) {
    if ([BitConverter]::ToUInt32($bytes, $off) -ne $UF2_MAGIC0 -or
        [BitConverter]::ToUInt32($bytes, $off + 4) -ne $UF2_MAGIC1 -or
        [BitConverter]::ToUInt32($bytes, $off + 508) -ne $UF2_MAGIC_END) {
        Fail "Invalid UF2 magic at block offset $off." 2
    }
    $flags = [BitConverter]::ToUInt32($bytes, $off + 8)
    if (($flags -band $UF2_FLAG_FAMILY_ID) -eq 0) {
        Fail ("UF2 block at offset {0} has no family ID flag (expected nRF52840 family 0x{1:X8})." -f $off, $UF2_FAMILY_NRF52840) 2
    }
    $family = [BitConverter]::ToUInt32($bytes, $off + 28)
    if ($family -ne $UF2_FAMILY_NRF52840) {
        Fail ("Unexpected UF2 family ID 0x{0:X8} at offset {1} (expected 0x{2:X8})." -f $family, $off, $UF2_FAMILY_NRF52840) 2
    }
    $payloadSize = [BitConverter]::ToUInt32($bytes, $off + 16)
    $blockNo = [BitConverter]::ToUInt32($bytes, $off + 20)
    $numBlocks = [BitConverter]::ToUInt32($bytes, $off + 24)
    if ($payloadSize -lt 1 -or $payloadSize -gt 476) {
        Fail "Invalid UF2 payload size $payloadSize at block offset $off." 2
    }
    if ($numBlocks -lt 1 -or $blockNo -ge $numBlocks) {
        Fail "Invalid UF2 block numbering at block offset $off (block $blockNo of $numBlocks)." 2
    }
}

$actualSha256 = (Get-RoBaSha256Hex -Bytes $bytes).ToLowerInvariant()
if ($ExpectedSha256 -and $actualSha256 -cne $ExpectedSha256) {
    Fail "SHA-256 mismatch: actual $actualSha256, expected $ExpectedSha256." 2
}

$blockCount = [int]($len / 512)
if ($ValidateOnly) {
    $extra = ''
    if ($ExpectedBuildId) {
        $extra = ", build_id $ExpectedBuildId"
        if ($VerifySide) { $extra += " ($VerifySide)" }
    }
    Write-Host ("UF2 validation OK: {0} block(s), {1} bytes, family 0xADA52840, SHA-256 {2}{3}" -f $blockCount, $len, $actualSha256, $extra)
    exit 0
}

# ------------------------------------------------------------ drive / port IO
function Get-Uf2Volumes {
    $volumes = @()
    try {
        $disks = Get-CimInstance -ClassName Win32_LogicalDisk -ErrorAction Stop
    } catch {
        return $volumes
    }
    foreach ($disk in $disks) {
        if ($disk.DeviceID -notmatch '^[A-Z]:$') { continue }
        $root = "$($disk.DeviceID)\"
        $infoPath = [IO.Path]::Combine($root, 'INFO_UF2.TXT')
        if (-not (Test-RoBaPathSafe $infoPath)) { continue }
        $info = @{}
        try {
            foreach ($line in (Get-Content -LiteralPath $infoPath -ErrorAction Stop)) {
                if ($line -match '^([^:]+):\s*(.*)$') {
                    $info[$Matches[1].Trim()] = $Matches[2].Trim()
                }
            }
        } catch {
            continue
        }
        $volumes += [pscustomobject]@{
            Root       = $root
            VolumeName = $disk.VolumeName
            Model      = $info['Model']
            BoardId    = $info['Board-ID']
            Info       = $info
        }
    }
    return $volumes
}

function Get-MatchingUf2Volumes([object[]]$Volumes, [string[]]$BoardIds) {
    $out = @()
    if ($null -eq $Volumes) { return $out }
    foreach ($v in $Volumes) {
        if ($BoardIds -contains $v.BoardId) { $out += $v }
    }
    return $out
}

function Find-RobaComPort([string]$Requested) {
    $candidates = @()
    $pnps = @(Get-CimInstance -ClassName Win32_PnPEntity | Where-Object { $_.DeviceID -like '*VID_1D50&PID_615E*' })
    foreach ($p in $pnps) {
        if ($p.Name -match '\((COM\d+)\)') {
            $candidates += $Matches[1]
        }
    }
    $candidates = @($candidates | Sort-Object -Unique)
    if ($Requested) {
        if ($candidates -contains $Requested) { return $Requested }
        Fail "Port $Requested is not a roBa CDC port (VID_1D50&PID_615E). Found: $($candidates -join ', ')" 3
    }
    if ($candidates.Count -eq 0) {
        Fail 'No roBa CDC COM port (VID_1D50&PID_615E) found. Is roBa_R connected by USB?' 3
    }
    if ($candidates.Count -gt 1) {
        Fail "Multiple roBa CDC COM ports found ($($candidates -join ', ')); pass -Port explicitly." 3
    }
    return $candidates[0]
}

function Send-Touch1200([string]$PortName) {
    $sp = $null
    try {
        # Prime at 9600: usbser sends SET_LINE_CODING only when the rate
        # changes, and this also probes whether another program owns the port.
        $sp = New-Object System.IO.Ports.SerialPort($PortName, 9600, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
        $sp.Handshake = [System.IO.Ports.Handshake]::None
        $sp.DtrEnable = $true
        $sp.Open()
        $sp.Close()
        $sp.Dispose()
        $sp = $null
        Start-Sleep -Milliseconds 120

        $sp = New-Object System.IO.Ports.SerialPort($PortName, 1200, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
        $sp.Handshake = [System.IO.Ports.Handshake]::None
        $sp.DtrEnable = $true
        $sp.Open()
        Start-Sleep -Milliseconds 150
        try { $sp.DtrEnable = $false } catch { }
        try { $sp.Close() } catch { }
        try { $sp.Dispose() } catch { }
        $sp = $null
    } catch [System.UnauthorizedAccessException] {
        Fail "COM port $PortName is busy or access is denied. Close ZMK Studio and serial monitors, then retry." 4
    } catch {
        # If the device resets during the touch, open/close can throw. The
        # wait for the UF2 drive decides whether the touch worked.
        Write-Verbose "1200-baud touch ended with: $($_.Exception.Message)"
        if ($sp) { try { $sp.Dispose() } catch { } }
    }
}

# --------------------------------------------------------------- choose drive
$existingVolumes = @(Get-Uf2Volumes)
$existingMatching = @(Get-MatchingUf2Volumes -Volumes $existingVolumes -BoardIds $ExpectedBoardId)

if ($ManualBootloader) {
    if ($existingMatching.Count -eq 0) {
        Fail "No matching XIAO UF2 drive found (expected Board-ID: $($ExpectedBoardId -join ', ')). Put the half into its UF2 bootloader and connect it by USB." 5
    }
    if ($existingMatching.Count -gt 1) {
        Fail "More than one matching XIAO UF2 drive found ($(($existingMatching | ForEach-Object { $_.Root }) -join ', ')); connect only the half being flashed." 5
    }
    $target = $existingMatching[0]
} else {
    if ($existingMatching.Count -gt 0) {
        Fail "A matching XIAO UF2 drive is already mounted ($(($existingMatching | ForEach-Object { $_.Root }) -join ', ')). Use -ManualBootloader to flash it explicitly, or unplug/replug the half first." 5
    }
    $beforeRoots = @($existingVolumes | ForEach-Object { $_.Root })
    $portName = Find-RobaComPort -Requested $Port
    Write-Host "Sending 1200-baud touch on $portName ..."
    Send-Touch1200 -PortName $portName

    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    $target = $null
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
        $vols = @(Get-Uf2Volumes)
        $newVols = @($vols | Where-Object { $beforeRoots -notcontains $_.Root })
        $newMatching = @(Get-MatchingUf2Volumes -Volumes $newVols -BoardIds $ExpectedBoardId)
        if ($newMatching.Count -eq 1) {
            $target = $newMatching[0]
            break
        }
        if ($newMatching.Count -gt 1) {
            Fail "Multiple matching XIAO UF2 drives appeared ($(($newMatching | ForEach-Object { $_.Root }) -join ', ')); connect only one half." 5
        }
        foreach ($nv in $newVols) {
            if ($ExpectedBoardId -notcontains $nv.BoardId) {
                Write-Verbose "Ignoring UF2 drive $($nv.Root) with Board-ID '$($nv.BoardId)'."
            }
        }
    }
    if ($null -eq $target) {
        Fail "Timed out after $TimeoutSec s waiting for a matching XIAO UF2 drive (Board-ID: $($ExpectedBoardId -join ', '))." 5
    }
}

Write-Host "Target: $($target.Root)  Model='$($target.Model)'  Board-ID='$($target.BoardId)'"
if ($target.Model -and $target.Model -notlike '*XIAO nRF52840*') {
    Write-Warning "INFO_UF2.TXT Model is '$($target.Model)', not the expected Seeed XIAO nRF52840."
}

# --------------------------------------------------------------------- write
$dest = [IO.Path]::Combine($target.Root, [IO.Path]::GetFileName($uf2Path))
$written = 0
$writeError = $null
try {
    $fs = [IO.FileStream]::new($dest, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite, 512, [IO.FileOptions]::None)
    try {
        $chunk = New-Object byte[] 512
        for ($off = 0; $off -lt $len; $off += 512) {
            [Array]::Copy($bytes, $off, $chunk, 0, 512)
            $fs.Write($chunk, 0, 512)
            $written += 512
        }
        try {
            $fs.Flush($true)
        } catch {
            $writeError = $_.Exception
        }
    } finally {
        try { $fs.Dispose() } catch { }
    }
} catch {
    $writeError = $_.Exception
}

if ($writeError) {
    Write-Host "Write/flush error after $written/$len bytes: $($writeError.Message)"
}

# The bootloader resets as soon as it accepts the final UF2 block, so the
# drive normally disappears before Windows confirms the last write.
$gone = $false
$infoPath = [IO.Path]::Combine($target.Root, 'INFO_UF2.TXT')
$deadlineRemoval = (Get-Date).AddSeconds(10)
while ((Get-Date) -lt $deadlineRemoval) {
    try {
        $stillThere = Test-Path -LiteralPath $infoPath
    } catch {
        $stillThere = $false
    }
    if (-not $stillThere) {
        $gone = $true
        break
    }
    Start-Sleep -Milliseconds 150
}

$minusLast = [Math]::Max(0, $len - 512)
$enoughWritten = ($written -eq $len) -or ($written -gt 0 -and $written -ge $minusLast)

if (-not $gone) {
    Fail "UF2 drive did not disappear within 10 s (wrote $written/$len bytes). Check the device manually; do not assume success." 6
}
if (-not $enoughWritten) {
    Fail "UF2 drive disappeared after only $written/$len bytes; flashing may be incomplete. Put the half back into bootloader mode and retry." 7
}
Write-Host "Flash accepted: wrote $written/$len bytes and the UF2 drive disappeared (device reset)."

# --------------------------------------------------- post-flash build ID check
$hidHelperSource = @'
using System;
using System.Runtime.InteropServices;

public static class RoBaFlashHid
{
    private static readonly IntPtr InvalidHandleValue = new IntPtr(-1);
    private const uint DIGCF_PRESENT = 0x00000002;
    private const uint DIGCF_DEVICE_INTERFACE = 0x00000010;
    private const int ERROR_NO_MORE_ITEMS = 259;
    private const uint GENERIC_READ = 0x80000000;
    private const uint FILE_SHARE_READ = 0x00000001;
    private const uint FILE_SHARE_WRITE = 0x00000002;
    private const uint OPEN_EXISTING = 3;
    private const ushort ROBA_VID = 0x1D50;
    private const ushort ROBA_PID = 0x615E;
    private const ushort ROBA_USAGE_PAGE = 0xFF60;
    private const ushort ROBA_USAGE = 0x0001;
    private const int HIDP_STATUS_SUCCESS = 0x00110000;

    [StructLayout(LayoutKind.Sequential)]
    private struct SP_DEVICE_INTERFACE_DATA
    {
        public int cbSize;
        public Guid InterfaceClassGuid;
        public int Flags;
        public IntPtr Reserved;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct HIDD_ATTRIBUTES
    {
        public int Size;
        public ushort VendorID;
        public ushort ProductID;
        public ushort VersionNumber;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct HIDP_CAPS
    {
        public ushort Usage;
        public ushort UsagePage;
        public ushort InputReportByteLength;
        public ushort OutputReportByteLength;
        public ushort FeatureReportByteLength;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 17)]
        public ushort[] Reserved;
        public ushort NumberLinkCollectionNodes;
        public ushort NumberInputButtonCaps;
        public ushort NumberInputValueCaps;
        public ushort NumberInputDataIndices;
        public ushort NumberOutputButtonCaps;
        public ushort NumberOutputValueCaps;
        public ushort NumberOutputDataIndices;
        public ushort NumberFeatureButtonCaps;
        public ushort NumberFeatureValueCaps;
        public ushort NumberFeatureDataIndices;
    }

    [DllImport("hid.dll")]
    private static extern void HidD_GetHidGuid(out Guid hidGuid);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern IntPtr SetupDiGetClassDevs(ref Guid classGuid, IntPtr enumerator, IntPtr hwndParent, uint flags);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiEnumDeviceInterfaces(IntPtr deviceInfoSet, IntPtr deviceInfoData, ref Guid interfaceClassGuid, uint memberIndex, ref SP_DEVICE_INTERFACE_DATA deviceInterfaceData);

    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr deviceInfoSet, ref SP_DEVICE_INTERFACE_DATA deviceInterfaceData, IntPtr deviceInterfaceDetailData, int deviceInterfaceDetailDataSize, out int requiredSize, IntPtr deviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr deviceInfoSet);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr CreateFile(string fileName, uint desiredAccess, uint shareMode, IntPtr securityAttributes, uint creationDisposition, uint flagsAndAttributes, IntPtr templateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr handle);

    [DllImport("hid.dll", SetLastError = true)]
    private static extern bool HidD_GetAttributes(IntPtr hidDeviceObject, ref HIDD_ATTRIBUTES attributes);

    [DllImport("hid.dll", SetLastError = true)]
    private static extern bool HidD_GetPreparsedData(IntPtr hidDeviceObject, out IntPtr preparsedData);

    [DllImport("hid.dll")]
    private static extern bool HidD_FreePreparsedData(IntPtr preparsedData);

    [DllImport("hid.dll")]
    private static extern int HidP_GetCaps(IntPtr preparsedData, out HIDP_CAPS capabilities);

    [DllImport("hid.dll", SetLastError = true)]
    private static extern bool HidD_GetFeature(IntPtr hidDeviceObject, [In, Out] byte[] reportBuffer, int reportBufferLength);

    private static string GetDevicePath(IntPtr deviceInfoSet, ref SP_DEVICE_INTERFACE_DATA interfaceData)
    {
        int required = 0;
        SetupDiGetDeviceInterfaceDetail(deviceInfoSet, ref interfaceData, IntPtr.Zero, 0, out required, IntPtr.Zero);
        if (required <= 0)
        {
            return null;
        }
        IntPtr detail = Marshal.AllocHGlobal(required);
        try
        {
            Marshal.WriteInt32(detail, IntPtr.Size == 8 ? 8 : 6);
            int required2 = 0;
            if (!SetupDiGetDeviceInterfaceDetail(deviceInfoSet, ref interfaceData, detail, required, out required2, IntPtr.Zero))
            {
                return null;
            }
            return Marshal.PtrToStringUni(IntPtr.Add(detail, sizeof(int)));
        }
        finally
        {
            Marshal.FreeHGlobal(detail);
        }
    }

    private static byte[] ReadIfRoba(IntPtr handle)
    {
        HIDD_ATTRIBUTES attributes = new HIDD_ATTRIBUTES();
        attributes.Size = Marshal.SizeOf(typeof(HIDD_ATTRIBUTES));
        if (!HidD_GetAttributes(handle, ref attributes))
        {
            return null;
        }
        if (attributes.VendorID != ROBA_VID || attributes.ProductID != ROBA_PID)
        {
            return null;
        }
        IntPtr preparsed = IntPtr.Zero;
        if (!HidD_GetPreparsedData(handle, out preparsed))
        {
            return null;
        }
        HIDP_CAPS caps;
        try
        {
            if (HidP_GetCaps(preparsed, out caps) != HIDP_STATUS_SUCCESS)
            {
                return null;
            }
        }
        finally
        {
            HidD_FreePreparsedData(preparsed);
        }
        if (caps.UsagePage != ROBA_USAGE_PAGE || caps.Usage != ROBA_USAGE)
        {
            return null;
        }
        int length = (int)caps.FeatureReportByteLength;
        if (length < 19)
        {
            return null;
        }
        byte[] report = new byte[length];
        report[0] = 2;
        if (!HidD_GetFeature(handle, report, length))
        {
            return null;
        }
        if (report[0] != 2)
        {
            return null;
        }
        byte[] status = new byte[18];
        Array.Copy(report, 1, status, 0, 18);
        return status;
    }

    public static byte[] TryReadBuildStatus()
    {
        Guid hidGuid;
        HidD_GetHidGuid(out hidGuid);
        IntPtr set = SetupDiGetClassDevs(ref hidGuid, IntPtr.Zero, IntPtr.Zero, DIGCF_PRESENT | DIGCF_DEVICE_INTERFACE);
        if (set == InvalidHandleValue)
        {
            return null;
        }
        try
        {
            for (uint index = 0; ; index++)
            {
                SP_DEVICE_INTERFACE_DATA data = new SP_DEVICE_INTERFACE_DATA();
                data.cbSize = Marshal.SizeOf(typeof(SP_DEVICE_INTERFACE_DATA));
                if (!SetupDiEnumDeviceInterfaces(set, IntPtr.Zero, ref hidGuid, index, ref data))
                {
                    if (Marshal.GetLastWin32Error() == ERROR_NO_MORE_ITEMS)
                    {
                        return null;
                    }
                    continue;
                }
                string path = GetDevicePath(set, ref data);
                if (path == null)
                {
                    continue;
                }
                IntPtr handle = CreateFile(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, IntPtr.Zero, OPEN_EXISTING, 0, IntPtr.Zero);
                if (handle == InvalidHandleValue)
                {
                    continue;
                }
                try
                {
                    byte[] status = ReadIfRoba(handle);
                    if (status != null)
                    {
                        return status;
                    }
                }
                finally
                {
                    CloseHandle(handle);
                }
            }
        }
        finally
        {
            SetupDiDestroyDeviceInfoList(set);
        }
    }
}
'@

function Get-RobaBuildStatusPayload {
    if (-not ([System.Management.Automation.PSTypeName]'RoBaFlashHid').Type) {
        Add-Type -TypeDefinition $hidHelperSource -Language CSharp -ErrorAction Stop
    }
    $result = [RoBaFlashHid]::TryReadBuildStatus()
    if ($null -eq $result) { return $null }
    return ,$result
}

function Get-BuildIdHex($Payload, [int]$Offset) {
    $sb = New-Object System.Text.StringBuilder
    for ($i = 0; $i -lt 8; $i++) {
        $value = [int]$Payload[$Offset + $i]
        [void]$sb.Append($value.ToString('x2'))
    }
    return $sb.ToString()
}

function Get-BuildStatusSummary($Payload) {
    if ($null -eq $Payload -or $Payload.Length -ne 18) {
        return 'no roBa USB HID build report seen'
    }
    $flags = [int]$Payload[1]
    $r = '-'
    $l = '-'
    if (($flags -band 1) -ne 0) { $r = Get-BuildIdHex $Payload 2 }
    if (($flags -band 2) -ne 0) { $l = Get-BuildIdHex $Payload 10 }
    return ("version={0} flags=0x{1:x2} R={2} L={3}" -f [int]$Payload[0], $flags, $r, $l)
}

function Test-BuildStatusMatch($Payload, [string]$VerifySideName, [string]$Id) {
    if ($null -eq $Payload -or $Payload.Length -ne 18) { return $false }
    if ([int]$Payload[0] -ne 1) { return $false }
    $flags = [int]$Payload[1]
    if (($flags -band 0xFC) -ne 0) { return $false }
    if ($VerifySideName -eq 'R') {
        if (($flags -band 1) -eq 0) { return $false }
        return ((Get-BuildIdHex $Payload 2) -ceq $Id)
    }
    if ($VerifySideName -eq 'L') {
        if (($flags -band 2) -eq 0) { return $false }
        return ((Get-BuildIdHex $Payload 10) -ceq $Id)
    }
    if (($flags -band 1) -ne 0 -and (Get-BuildIdHex $Payload 2) -ceq $Id) { return $true }
    if (($flags -band 2) -ne 0 -and (Get-BuildIdHex $Payload 10) -ceq $Id) { return $true }
    return $false
}

$verifyNeeded = (-not $SkipVerifyBuildId) -and [bool]$ExpectedBuildId
if ($verifyNeeded) {
    $sideLabel = $VerifySide
    if (-not $sideLabel) { $sideLabel = 'R or L' }
    Write-Host "Waiting up to $VerifyTimeoutSec s for build ID $ExpectedBuildId ($sideLabel) via USB HID Feature Report 2 ..."
    $deadlineVerify = (Get-Date).AddSeconds($VerifyTimeoutSec)
    $lastStatus = $null
    $verified = $false
    while ((Get-Date) -lt $deadlineVerify) {
        $status = $null
        try {
            $status = Get-RobaBuildStatusPayload
        } catch {
            Write-Verbose "HID build status read failed: $($_.Exception.Message)"
            $status = $null
        }
        if ($null -ne $status) {
            $lastStatus = $status
            if (Test-BuildStatusMatch $status $VerifySide $ExpectedBuildId) {
                $verified = $true
                break
            }
        }
        Start-Sleep -Milliseconds 500
    }
    if (-not $verified) {
        $summary = Get-BuildStatusSummary $lastStatus
        $sideHint = ''
        if ($VerifySide -eq 'L') {
            $sideHint = ' The left build ID is reported by the right half over BLE; keep roBa_R connected by USB and powered.'
        }
        Fail "Build ID verification failed: expected $ExpectedBuildId for side $sideLabel; last seen: $summary.$sideHint Use -SkipVerifyBuildId to omit this check." 8
    }
    Write-Host "Build ID verified: $ExpectedBuildId ($sideLabel) matches USB HID Feature Report 2."
} elseif ($SkipVerifyBuildId) {
    Write-Host 'Build ID verification skipped (-SkipVerifyBuildId).'
} else {
    Write-Host 'No expected build ID; skipping post-flash build ID verification.'
}

# --------------------------------------------------------------- optional record
if ($RecordFlash) {
    $recordScript = Join-Path $PSScriptRoot 'Record-RoBaFlash.ps1'
    if (-not (Test-Path -LiteralPath $recordScript -PathType Leaf)) {
        Fail "Record-RoBaFlash.ps1 not found next to this script: $recordScript" 9
    }
    try {
        $recordArgs = @{ Manifest = $Manifest; Side = $Side; ConfirmedAlreadyFlashed = $true }
        if ($RecordPath) { $recordArgs['RecordPath'] = $RecordPath }
        & $recordScript @recordArgs
    } catch {
        Fail "Flash record failed: $($_.Exception.Message)" 9
    }
}

Write-Host 'Flash succeeded.'
exit 0
