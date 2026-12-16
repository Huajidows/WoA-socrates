[CmdletBinding()]
param(
    [switch]$Run,
    [string]$OutputPath
)

$ErrorActionPreference = 'Stop'
if (!$OutputPath) { $OutputPath = Join-Path $PSScriptRoot 'ProbeV14-device.json' }
$ServiceName = 'SocratesPasPrepProbe'
$DriverPath = Join-Path $PSScriptRoot 'SocratesPasPrepProbe.sys'
$ManifestPath = Join-Path $PSScriptRoot 'SHA256SUMS'
$ServiceRegistryPath = 'HKLM:\SYSTEM\CurrentControlSet\Services\SocratesPasPrepProbe'
$RequiredDevices = @('ACPI\SHNG0001', 'ACPI\SHNG0002', 'ACPI\SHNG0003')
$MaskNames = @(
    'SMEM',
    'IPCC',
    'MSS',
    'SPU_SHARED',
    'UEFI_RMTFS',
    'AndroidRmtfsSample'
)
$FirmwareMaskNames = @(
    'MPSS',
    'MPSS_DTB',
    'IPA',
    'IPA_GSI',
    'MPSS_DSM',
    'AndroidRmtfsSample'
)

function Get-ExpectedDriverHash {
    param([string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Missing checksum manifest: $Path"
    }
    $hashes = @()
    foreach ($line in Get-Content -LiteralPath $Path -Encoding ASCII) {
        if ($line -match '^([0-9A-Fa-f]{64})\s{2,}(?:\*)?(.+)$') {
            $name = [IO.Path]::GetFileName($Matches[2].Trim())
            if ($name -ieq 'SocratesPasPrepProbe.sys') {
                $hashes += $Matches[1].ToUpperInvariant()
            }
        }
    }
    if ($hashes.Count -ne 1) {
        throw 'Expected one probe entry'
    }
    return $hashes[0]
}

function Assert-DriverHash {
    if (-not (Test-Path -LiteralPath $DriverPath -PathType Leaf)) {
        throw "Missing driver: $DriverPath"
    }
    $expected = Get-ExpectedDriverHash -Path $ManifestPath
    $actual = (Get-FileHash -LiteralPath $DriverPath -Algorithm SHA256).Hash.ToUpperInvariant()
    if ($actual -cne $expected) {
        throw "Probe SHA-256 mismatch. Expected $expected, got $actual"
    }
    return $actual
}

function Assert-NativeArm64Administrator {
    if (-not [Environment]::Is64BitProcess -or $env:PROCESSOR_ARCHITECTURE -cne 'ARM64') {
        throw 'Run this script in native ARM64 64-bit PowerShell'
    }
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Run this script from an elevated PowerShell session'
    }
}

function Get-PresentDeviceIds {
    $command = Get-Command Get-PnpDevice -ErrorAction SilentlyContinue
    if ($null -ne $command) {
        return @(Get-PnpDevice -PresentOnly -ErrorAction Stop | ForEach-Object { $_.InstanceId })
    }
    return @(Get-CimInstance -ClassName Win32_PnPEntity -ErrorAction Stop |
        Where-Object { $_.Present -ne $false } |
        ForEach-Object { $_.DeviceID })
}

function Assert-RequiredDevices {
    $bios = Get-ItemProperty -LiteralPath 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS'
    if ($bios.BaseBoardProduct -ne 'socrates' -or $bios.BIOSVendor -ne 'Project Silicium') {
        throw 'Expected Project Silicium on socrates'
    }
    $audio = Invoke-Sc -Arguments @('query','QcomAudio')
    if ($audio.Text -notmatch ':\s+4\s+RUNNING') { throw 'QcomAudio is not running' }
    $ids = Get-PresentDeviceIds
    foreach ($required in $RequiredDevices) {
        $found = $false
        foreach ($id in $ids) {
            if ($null -ne $id -and ($id -ieq $required -or $id.StartsWith($required + '\', [StringComparison]::OrdinalIgnoreCase))) {
                $found = $true
                break
            }
        }
        if (-not $found) {
            throw "Required device is absent: $required"
        }
    }
}

function Invoke-Sc {
    param([string[]]$Arguments, [switch]$AllowFailure)

    $text = (& "$env:SystemRoot\System32\sc.exe" @Arguments 2>&1 | Out-String).Trim()
    $code = $LASTEXITCODE
    if (-not $AllowFailure -and $code -ne 0) {
        throw "sc.exe $($Arguments[0]) failed with exit code $code. $text"
    }
    return [pscustomobject]@{ ExitCode = $code; Text = $text }
}

function Convert-ProbeRecord {
    param([byte[]]$Bytes, [string]$DriverHash)

    if ($null -eq $Bytes -or $Bytes.Length -ne 264) {
        throw 'ProbeV14 must be a 264-byte REG_BINARY value'
    }
    $words = New-Object 'UInt32[]' 66
    for ($index = 0; $index -lt $words.Length; $index++) {
        $words[$index] = [BitConverter]::ToUInt32($Bytes, $index * 4)
    }
    if ($words[0] -ne 14 -or $words[1] -ne 6 -or
        [BitConverter]::ToString($Bytes,16,16) -ne '00-00-D0-81-00-80-40-00-00-00-08-04-00-00-2E-9B') {
        throw 'Unexpected ProbeV14 version, target count or bases'
    }
    if ($words[2] -lt 1 -or $words[2] -ge 4096) { throw 'Invalid range count' }
    if ($words[3] -gt 63) {
        throw ('ProbeV14 contains unknown overlap-mask bits: 0x{0:X8}' -f $words[3])
    }
    if ($words[32] -gt 63) {
        throw ('ProbeV14 contains unknown firmware overlap-mask bits: 0x{0:X8}' -f $words[32])
    }
    if ([bool]($words[3] -band 32) -ne [bool]($words[32] -band 32)) {
        throw 'Android RMTFS overlap observations disagree'
    }
    $states = @('parsed','skipped','allocationFailed','mappingFailed','unstable','invalid')
    if ($words[8] -ge $states.Count -or ((($words[3] -ne 0 -or $words[32] -ne 0)) -ne ($words[8] -eq 1))) {
        throw 'Inconsistent SMEM state'
    }
    $partitions = [ordered]@{}
    $issue = $null
    foreach ($i in 9,11) {
        $id = if ($i -eq 9) { 'modem' } else { 'adsp' }
        $offset = [long]$words[$i]
        $length = [long]$words[$i+1]
        if ($offset -eq 0 -and $length -eq 0) { $partitions[$id]=$null; continue }
        if ($words[8] -eq 5 -and !$length -and $offset -in (1..6)) {
            $issue = $id + ' ' + @('header','count','range','cacheline','overlap','duplicate')[$offset-1]
            $partitions[$id]=$null
            continue
        }
        if ($words[8] -ne 0 -or $offset -eq 0 -or $length -lt 64 -or $offset+$length -gt 0x1ff000) {
            throw 'Invalid SMEM partition'
        }
        $partitions[$id] = [ordered]@{ offset=$offset; bytes=$length }
    }
    $details = [ordered]@{}
    for ($bit = 0; $bit -lt $MaskNames.Count; $bit++) {
        $details[$MaskNames[$bit]] = [bool]($words[3] -band (1 -shl $bit))
    }
    $firmwareDetails = [ordered]@{}
    for ($bit = 0; $bit -lt $FirmwareMaskNames.Count; $bit++) {
        $firmwareDetails[$FirmwareMaskNames[$bit]] = [bool]($words[32] -band (1 -shl $bit))
    }
    $scanStates = @('complete','skipped','mapFailed','invalidHeader','invalidItems','unstable')
    if ($words[13] -ge $scanStates.Count) { throw 'Invalid item scan status' }
    $itemSizes = [ordered]@{
        '478' = [long]$words[15]
        '479' = [long]$words[16]
        '480' = [long]$words[17]
        '435' = [long]$words[18]
        '428' = [long]$words[19]
    }
    if ($words[13] -eq 0) {
        if ($words[8] -ne 0 -or !$partitions.modem -or
            $partitions.modem.offset -ne 0xEB000 -or $partitions.modem.bytes -ne 0x7C000 -or
            $words[14] -eq 0) {
            throw 'Completed item scan does not match the validated MPSS partition'
        }
        foreach ($size in $itemSizes.Values) {
            if ($size -gt $partitions.modem.bytes) { throw 'Invalid SMEM item size' }
        }
    } elseif ($words[13] -eq 1 -and ($words[14] -ne 0 -or ($itemSizes.Values | Where-Object { $_ -ne 0 }))) {
        throw 'Skipped item scan contains results'
    }
    $descriptorStates = @('stable','skipped','invalidDescriptor','unstable','invalidIndices')
    if ($words[20] -ge $descriptorStates.Count) { throw 'Invalid GLINK descriptor status' }
    $indices = [ordered]@{
        txTail = [long]$words[21]
        txHead = [long]$words[22]
        rxTail = [long]$words[23]
        rxHead = [long]$words[24]
    }
    if ($words[20] -eq 0) {
        if ($words[13] -ne 0 -or $itemSizes.'478' -ne 32) {
            throw 'Stable GLINK descriptor does not have a validated 32-byte item 478'
        }
        foreach ($queue in @(
            [pscustomobject]@{ Name='TX'; Size=$itemSizes.'479'; Tail=$indices.txTail; Head=$indices.txHead },
            [pscustomobject]@{ Name='RX'; Size=$itemSizes.'480'; Tail=$indices.rxTail; Head=$indices.rxHead }
        )) {
            if ($queue.Size -eq 0) {
                if ($queue.Tail -ne 0 -or $queue.Head -ne 0) {
                    throw "$($queue.Name) indices are nonzero without a FIFO"
                }
            } elseif (($queue.Tail -band 7) -ne 0 -or ($queue.Head -band 7) -ne 0) {
                throw "$($queue.Name) indices are not 8-byte aligned"
            } elseif ($queue.Tail -ge $queue.Size -or $queue.Head -ge $queue.Size) {
                throw "$($queue.Name) index is outside its FIFO"
            }
        }
    } elseif ($words[20] -in 1,2 -and ($indices.Values | Where-Object { $_ -ne 0 })) {
        throw 'Unexamined GLINK descriptor contains indices'
    }
    if ($words[25] -ge $scanStates.Count) { throw 'Invalid ADSP item scan status' }
    $adspItemSizes = [ordered]@{
        '478' = [long]$words[27]
        '479' = [long]$words[28]
        '480' = [long]$words[29]
        '443' = [long]$words[30]
        '429' = [long]$words[31]
    }
    if ($words[25] -ne 1) {
        if ($words[13] -ne 0 -or $words[8] -ne 0 -or !$partitions.adsp -or
            $partitions.adsp.offset -ne 0x19F000 -or $partitions.adsp.bytes -ne 0x60000) {
            throw 'ADSP item scan did not follow a validated MPSS scan and partition'
        }
    }
    if ($words[25] -eq 0) {
        if ($words[26] -eq 0) { throw 'Completed ADSP item scan has no headers' }
        foreach ($size in $adspItemSizes.Values) {
            if ($size -gt $partitions.adsp.bytes) { throw 'Invalid ADSP SMEM item size' }
        }
    } elseif ($words[25] -eq 1 -and ($words[26] -ne 0 -or ($adspItemSizes.Values | Where-Object { $_ -ne 0 }))) {
        throw 'Skipped ADSP item scan contains results'
    }
    $smp2pStates = @('valid','absent','invalidSize','invalidHeader','unstable','nameMissing','duplicateName')
    $smp2p = [ordered]@{}
    foreach ($entry in @(
        [pscustomobject]@{ Name='modemInbound435'; Word=33; Scan=$words[13]; Size=$itemSizes.'435'; Mask=0x8F },
        [pscustomobject]@{ Name='modemOutbound428'; Word=35; Scan=$words[13]; Size=$itemSizes.'428'; Mask=0x01 },
        [pscustomobject]@{ Name='adspInbound443'; Word=37; Scan=$words[25]; Size=$adspItemSizes.'443'; Mask=0x8F },
        [pscustomobject]@{ Name='adspOutbound429'; Word=39; Scan=$words[25]; Size=$adspItemSizes.'429'; Mask=0x01 }
    )) {
        $status = $words[$entry.Word]
        $flags = $words[$entry.Word + 1]
        if ($status -ge $smp2pStates.Count) {
            throw "Invalid SMP2P status for $($entry.Name)"
        }
        if ($status -eq 0) {
            if ($entry.Scan -ne 0 -or $entry.Size -ne 340) {
                throw "Valid SMP2P entry lacks a complete 340-byte item for $($entry.Name)"
            }
            if (($flags -band (-bnot $entry.Mask)) -ne 0) {
                throw "SMP2P flags exceed the allowed mask for $($entry.Name)"
            }
        } elseif ($flags -ne 0) {
            throw "Unusable SMP2P entry contains flags for $($entry.Name)"
        }
        $smp2p[$entry.Name] = [ordered]@{
            status = $smp2pStates[$status]
            flags = [long]$flags
        }
    }
    $windowStates = @('verified','skipped','allocationFailed','invalidLayout')
    $state = $words[41]
    $pages = $words[42]
    $skip = ($words[3] -or $words[32] -or $words[8] -or $words[13] -or $words[25])
    if ($state -ge $windowStates.Count -or ($skip -ne ($state -eq 1)) -or
        ($state -eq 0 -and $pages -ne 640) -or
        ($state -in 1,2 -and $pages -ne 0) -or ($state -eq 3 -and $pages -ge 640)) {
        throw 'Inconsistent private allocation result'
    }
    $replayMask = $words[43]
    $allowedReplayMasks = @(0,1,3,7,15,31,63,127,255)
    if ($replayMask -notin $allowedReplayMasks) {
        throw ('Replay mask is not a cumulative prefix: 0x{0:X8}' -f $replayMask)
    }
    if (($state -ne 0 -or $pages -ne 640) -and $replayMask -ne 0) {
        throw 'Replay result requires a verified private allocation'
    }
    $replayStepNames = @('hello','open','allocate','write','read','boundsReject','close','staleReject')
    $completedReplaySteps = @()
    for ($bit = 0; $bit -lt $replayStepNames.Count; $bit++) {
        if ($replayMask -band (1 -shl $bit)) {
            $completedReplaySteps += $replayStepNames[$bit]
        }
    }
    $transportMask = $words[44]
    $allowedTransportMasks = @(0,1,3,7,15,31)
    if ($transportMask -notin $allowedTransportMasks) {
        throw ('Transport mask is not a cumulative prefix: 0x{0:X8}' -f $transportMask)
    }
    if (($state -ne 0 -or $pages -ne 640 -or $replayMask -ne 255) -and $transportMask -ne 0) {
        throw 'Transport result requires verified allocation and replay'
    }
    $transportStepNames = @('open','wrap','fragment','dispatch','close')
    $completedTransportSteps = @()
    for ($bit = 0; $bit -lt $transportStepNames.Count; $bit++) {
        if ($transportMask -band (1 -shl $bit)) {
            $completedTransportSteps += $transportStepNames[$bit]
        }
    }
    $scmAvailMask = $words[45]
    $scmPasMask = $words[46]
    $scmErrWord = $words[47]
    $scmSkipped = ($scmErrWord -eq 0x80000000L)
    $expectScmSkip = ($skip -or $state -ne 0)
    if ($scmSkipped -ne $expectScmSkip) {
        throw 'Inconsistent SCM capability probe skip state'
    }
    if ($scmSkipped) {
        if ($scmAvailMask -ne 0 -or $scmPasMask -ne 0) {
            throw 'Skipped SCM capability probe contains results'
        }
    } else {
        if ($scmAvailMask -gt 0x1FF) {
            throw ('SCM availability mask contains unknown bits: 0x{0:X8}' -f $scmAvailMask)
        }
        if ($scmPasMask -gt 0x0F) {
            throw ('SCM PAS mask contains unknown bits: 0x{0:X8}' -f $scmPasMask)
        }
        if (($scmAvailMask -band 0x100) -eq 0 -and $scmPasMask -ne 0) {
            throw 'SCM PAS results require PAS_IS_SUPPORTED availability'
        }
        if ($scmErrWord -gt 13) {
            throw ('Invalid SCM query error count: {0}' -f $scmErrWord)
        }
    }
    $scmCallNames = @('mpAssign','shmBridgeEnable','shmBridgeDelete','shmBridgeCreate','pasInitImage','pasMemSetup','pasAuthAndReset','pasShutdown','pasIsSupported')
    $availableCalls = @()
    for ($bit = 0; $bit -lt $scmCallNames.Count; $bit++) {
        if ($scmAvailMask -band (1 -shl $bit)) { $availableCalls += $scmCallNames[$bit] }
    }
    $scmPasNames = @('adsp_1','adspDtb_36','modem_4','modemDtb_38')
    $supportedPas = @()
    for ($bit = 0; $bit -lt $scmPasNames.Count; $bit++) {
        if ($scmPasMask -band (1 -shl $bit)) { $supportedPas += $scmPasNames[$bit] }
    }
    $assignMask = $words[48]
    $ownerStateWord = $words[49]
    $ownerNames = @('hlos','sharedMss','stranded')
    if ($ownerStateWord -ge $ownerNames.Count) {
        throw ('Invalid page ownership state: {0}' -f $ownerStateWord)
    }
    $assignSkipped = ($assignMask -eq 0x80000000L)
    $assignAllocFailed = ($assignMask -eq 0x40000000L)
    $expectAssignSkip = ($scmSkipped -or (($scmAvailMask -band 1) -eq 0))
    if ($assignSkipped -ne $expectAssignSkip) {
        throw 'Inconsistent MP_ASSIGN round-trip skip state'
    }
    if (-not $assignSkipped -and -not $assignAllocFailed -and $assignMask -gt 0x1F) {
        throw ('MP_ASSIGN step mask contains unknown bits: 0x{0:X8}' -f $assignMask)
    }
    $assignedBytes = $words[54]
    if (($assignSkipped -or $assignAllocFailed) -and $assignedBytes -ne 0) {
        throw 'Skipped or failed allocation has nonzero assignedBytes'
    }
    if (-not $assignSkipped -and -not $assignAllocFailed -and $assignedBytes -ne 0x280000) {
        throw ('Unexpected assignedBytes for RMTFS window: 0x{0:X8}' -f $assignedBytes)
    }
    $cmdDbRaw = $words[55]
    $modemIpccCallback = [bool]($cmdDbRaw -band 0x100)
    $cmdDbCode = $cmdDbRaw -band 0xFF
    $cmdDbStates = @('ok','skipped','allocFailed','mapFailed','badMagic')
    if ($cmdDbCode -ge $cmdDbStates.Count -or (($cmdDbRaw -band (-bnot 0x1FF)) -ne 0)) {
        throw ('Invalid CMD_DB status word: 0x{0:X8}' -f $cmdDbRaw)
    }
    if ($expectScmSkip -ne ($cmdDbCode -eq 1)) {
        throw 'Inconsistent CMD_DB skip state'
    }
    $arcNames = @('xo.lvl','cx.lvl','mss.lvl','lcx.lvl','lmx.lvl')
    $arcs = [ordered]@{}
    for ($i = 0; $i -lt $arcNames.Count; $i++) {
        $addr = $words[56 + $i * 2]
        $meta = $words[57 + $i * 2]
        $arcs[$arcNames[$i]] = [ordered]@{
            addr = ('0x{0:X8}' -f $addr)
            numVlvls = [long](($meta -shr 16) -band 0xFFFF)
            targetIdx = [long]($meta -band 0xFFFF)
        }
    }
    return [ordered]@{
        schemaVersion = $words[0]
        pasPrep = [ordered]@{
            cmdDbStatus = $cmdDbStates[$cmdDbCode]
            modemIpccCallback = $modemIpccCallback
            arcs = $arcs
        }
        mpAssignRoundtrip = [ordered]@{
            status = if ($assignSkipped) { 'skipped' } elseif ($assignAllocFailed) { 'allocationFailed' } elseif ($assignMask -eq 0x1F -and $ownerStateWord -eq 0) { 'passed' } else { 'failed' }
            assignedBytes = [long]$assignedBytes
            stepMask = ('0x{0:X8}' -f $assignMask)
            ownerState = $ownerNames[$ownerStateWord]
            shareR0 = ('0x{0:X8}' -f $words[50])
            shareR1 = ('0x{0:X8}' -f $words[51])
            reclaimR0 = ('0x{0:X8}' -f $words[52])
            reclaimR1 = ('0x{0:X8}' -f $words[53])
        }
        scmCaps = [ordered]@{
            status = if ($scmSkipped) { 'skipped' } else { 'probed' }
            availMask = ('0x{0:X3}' -f $scmAvailMask)
            availableCalls = $availableCalls
            pasMask = ('0x{0:X2}' -f $scmPasMask)
            supportedPas = $supportedPas
            queryErrors = if ($scmSkipped) { 0 } else { [long]$scmErrWord }
        }
        privateWindow = [ordered]@{ status=$windowStates[$state]; verifiedPages=$pages; requestedBytes=0x280000 }
        replay = [ordered]@{
            mask = ('0x{0:X2}' -f $replayMask)
            passed = ($replayMask -eq 255)
            completedSteps = $completedReplaySteps
        }
        transport = [ordered]@{
            mask = ('0x{0:X2}' -f $transportMask)
            passed = ($transportMask -eq 31)
            completedSteps = $completedTransportSteps
        }
        directory = $states[$words[8]]
        issue = $issue
        partitions = $partitions
        targetCount = $words[1]
        rangeCount = $words[2]
        windowsRamOverlapMask = ('0x{0:X8}' -f $words[3])
        overlaps = $details
        firmwareRamOverlapMask = ('0x{0:X8}' -f $words[32])
        firmwareOverlaps = $firmwareDetails
        bases = [ordered]@{
            SMEM = ('0x{0:X8}' -f $words[4])
            IPCC = ('0x{0:X8}' -f $words[5])
            MSS = ('0x{0:X8}' -f $words[6])
            SPU_SHARED = ('0x{0:X8}' -f $words[7])
        }
        itemScan = [ordered]@{
            status = $scanStates[$words[13]]
            scannedHeaderCount = $words[14]
            sizes = $itemSizes
        }
        glinkDescriptor = [ordered]@{
            status = $descriptorStates[$words[20]]
            txTail = $indices.txTail
            txHead = $indices.txHead
            rxTail = $indices.rxTail
            rxHead = $indices.rxHead
        }
        adspItemScan = [ordered]@{
            status = $scanStates[$words[25]]
            scannedHeaderCount = $words[26]
            sizes = $adspItemSizes
        }
        smp2p = $smp2p
        driverSha256 = $DriverHash
        capturedUtc = [DateTime]::UtcNow.ToString('o')
    }
}

if (-not $Run) {
    [pscustomobject]@{
        mode = 'dry-run'
        verifiedDriverHash = Assert-DriverHash
        service = $ServiceName
        startType = 'demand'
        driver = $DriverPath
        checksumManifest = $ManifestPath
        output = [IO.Path]::GetFullPath($OutputPath)
        requiredDevices = $RequiredDevices
        actions = @('validate prerequisites', 'create service', 'one-shot probe', 'verify stopped', 'read ProbeV14', 'delete service')
    } | ConvertTo-Json -Depth 4
    return
}

Assert-NativeArm64Administrator
$driverHash = Assert-DriverHash
Assert-RequiredDevices

if (Test-Path -LiteralPath $ServiceRegistryPath) {
    throw "Service $ServiceName already exists. Refusing to modify or delete it"
}

$created = $false
try {
    Invoke-Sc -Arguments @('create', $ServiceName, 'type=', 'kernel', 'start=', 'demand', 'binPath=', $DriverPath) | Out-Null
    $created = $true
    $start = Invoke-Sc -Arguments @('start', $ServiceName) -AllowFailure
    $state = Invoke-Sc -Arguments @('query', $ServiceName)
    if ($start.ExitCode -ne 50 -or $state.Text -notmatch ':\s+1\s+STOPPED') {
        throw "Unexpected one-shot state: $($start.Text) $($state.Text)"
    }
    $probe = (Get-ItemProperty -LiteralPath $ServiceRegistryPath -Name ProbeV14 -ErrorAction Stop).ProbeV14
    if ($probe -isnot [byte[]]) {
        throw 'ProbeV14 is not REG_BINARY'
    }
    $result = Convert-ProbeRecord -Bytes $probe -DriverHash $driverHash
    $outputFullPath = [IO.Path]::GetFullPath($OutputPath)
    $outputDirectory = [IO.Path]::GetDirectoryName($outputFullPath)
    if (-not [string]::IsNullOrEmpty($outputDirectory) -and -not (Test-Path -LiteralPath $outputDirectory -PathType Container)) {
        throw "Output directory does not exist: $outputDirectory"
    }
    $result | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $outputFullPath -Encoding UTF8
    Write-Output "Probe collected. Results: $outputFullPath"
    if ($result.directory -ne 'parsed' -or !$result.partitions.modem) {
        Write-Warning 'No validated MPSS partition. Check the diagnostic result.'
    }
    if ($result.itemScan.status -ne 'complete') {
        Write-Warning "SMEM item scan did not complete: $($result.itemScan.status)"
    }
    if ($result.glinkDescriptor.status -ne 'stable') {
        Write-Warning "GLINK descriptor was not stable: $($result.glinkDescriptor.status)"
    }
    if ($result.adspItemScan.status -ne 'complete') {
        Write-Warning "ADSP item scan did not complete: $($result.adspItemScan.status)"
    }
    if (!$result.replay.passed) {
        Write-Warning "RAM-only replay stopped after: $($result.replay.completedSteps -join ', ')"
    }
    if (!$result.transport.passed) {
        Write-Warning "Transport test stopped after: $($result.transport.completedSteps -join ', ')"
    }
    if ($result.windowsRamOverlapMask -ne '0x00000000' -or $result.firmwareRamOverlapMask -ne '0x00000000') {
        Write-Warning 'Target range overlaps Windows RAM. Do not map or load firmware.'
    }
}
finally {
    if ($created) {
        Invoke-Sc -Arguments @('delete', $ServiceName) | Out-Null
    }
}
