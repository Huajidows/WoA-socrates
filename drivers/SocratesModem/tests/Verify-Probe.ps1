$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Security
Add-Type -AssemblyName System.IO.Compression.FileSystem
$package = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..\out\SocratesModem\probe-v14')).Path
$zip = [IO.Compression.ZipFile]::OpenRead($package + '.zip')
try {
    if ($zip.Entries.Count -ne 3) { throw 'Unexpected package contents' }
    foreach ($item in 'SocratesPasPrepProbe.sys','Test-SocratesModem.ps1','SHA256SUMS') {
        $stream = $zip.GetEntry($item).Open()
        try {
            $actual = (Get-FileHash -InputStream $stream).Hash
            if ($actual -ne (Get-FileHash -LiteralPath (Join-Path $package $item)).Hash) {
                throw "Archive mismatch for $item"
            }
        } finally { $stream.Dispose() }
    }
} finally { $zip.Dispose() }
$pe = [IO.File]::ReadAllBytes((Join-Path $package 'SocratesPasPrepProbe.sys'))
$optional = [BitConverter]::ToUInt32($pe,60) + 24
$checksum = $optional + 64
$security = $optional + 144
$offset = [BitConverter]::ToUInt32($pe,$security)
$length = [BitConverter]::ToUInt32($pe,$offset)
if ($offset + [BitConverter]::ToUInt32($pe,$security+4) -ne $pe.Length) { throw 'Certificate boundary error' }
$cms = New-Object System.Security.Cryptography.Pkcs.SignedCms
$cms.Decode([byte[]]$pe[($offset+8)..($offset+$length-1)])
$cms.CheckSignature($true)
if ($cms.SignerInfos[0].Certificate.Thumbprint -ne '9698193173D10F3205F7CBD9E83EE9E4D66EBBA3') { throw 'Bad signer' }
$hashed = [byte[]]($pe[0..($checksum-1)] + $pe[($checksum+4)..($security-1)] + $pe[($security+8)..($offset-1)])
$hash = [Security.Cryptography.SHA256]::Create().ComputeHash($hashed)
if ([BitConverter]::ToString($hash) -ne [BitConverter]::ToString($cms.ContentInfo.Content[-32..-1])) {
    throw 'PE digest mismatch'
}
$plan = . (Join-Path $package 'Test-SocratesModem.ps1') | ConvertFrom-Json
if ($plan.mode -ne 'dry-run') { throw 'Expected dry run' }
$sampleWords = New-Object 'UInt32[]' 66
$sampleWords[0] = 14
$sampleWords[1] = 6
$sampleWords[2] = 3
$sampleWords[3] = 33
$sampleWords[4] = 2177892352
$sampleWords[5] = 0x00408000
$sampleWords[6] = 0x04080000
$sampleWords[7] = 2603483136
$sampleWords[8] = 1
$sampleWords[13] = 1
$sampleWords[20] = 1
$sampleWords[25] = 1
$sampleWords[32] = 32
$sampleWords[33] = 1
$sampleWords[35] = 1
$sampleWords[37] = 1
$sampleWords[39] = 1
$sampleWords[41] = 1
$sampleWords[47] = [uint32]2147483648
$sampleWords[48] = [uint32]2147483648
$sampleWords[55] = 1
$sample = New-Object byte[] 264
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
$record = Convert-ProbeRecord $sample $plan.verifiedDriverHash
if (!$record.overlaps.SMEM -or !$record.overlaps.AndroidRmtfsSample -or $record.overlaps.MSS -or
    !$record.firmwareOverlaps.AndroidRmtfsSample -or $record.firmwareOverlaps.MPSS) { throw 'Probe parsing failed' }
$sampleWords[3] = 64
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted invalid mask'
} catch {
    if ($_.Exception.Message -notlike '*unknown overlap-mask*') { throw }
}
$sampleWords[3] = 33
$sampleWords[32] = 64
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted invalid firmware mask'
} catch {
    if ($_.Exception.Message -notlike '*unknown firmware overlap-mask*') { throw }
}
$sampleWords[32] = 0
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted inconsistent Android RMTFS observations'
} catch {
    if ($_.Exception.Message -ne 'Android RMTFS overlap observations disagree') { throw }
}
$sampleWords[3] = 0
$sampleWords[32] = 1
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
$record = Convert-ProbeRecord $sample 'test'
if (!$record.firmwareOverlaps.MPSS -or $record.directory -ne 'skipped') {
    throw 'Firmware overlap did not skip the SMEM directory'
}
$sampleWords[8] = 0
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted parsed directory with firmware overlap'
} catch {
    if ($_.Exception.Message -ne 'Inconsistent SMEM state') { throw }
}
$sampleWords[3] = 0
$sampleWords[32] = 0
$sampleWords[8] = 0
$sampleWords[9] = 0xEB000
$sampleWords[10] = 0x7C000
$sampleWords[11] = 0x19F000
$sampleWords[12] = 0x60000
$sampleWords[13] = 0
$sampleWords[14] = 512
$sampleWords[15] = 4096
$sampleWords[18] = 8192
$sampleWords[20] = 2
$sampleWords[25] = 0
$sampleWords[26] = 4
$sampleWords[27] = 32
$sampleWords[28] = 0x4000
$sampleWords[29] = 0x4000
$sampleWords[30] = 64
$sampleWords[31] = 64
$sampleWords[41] = 0
$sampleWords[42] = 640
$sampleWords[45] = 0x1FF
$sampleWords[46] = 0x0F
$sampleWords[47] = 0
$sampleWords[48] = 0x1F
$sampleWords[49] = 0
$sampleWords[54] = 0x280000
$sampleWords[55] = 0x100
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
$record = Convert-ProbeRecord $sample 'test'
if ($record.partitions.modem.bytes -ne 0x7C000 -or $record.partitions.adsp.bytes -ne 0x60000 -or
    $record.itemScan.status -ne 'complete' -or $record.itemScan.scannedHeaderCount -ne 512 -or
    $record.itemScan.sizes.'478' -ne 4096 -or $record.itemScan.sizes.'479' -ne 0 -or
    $record.itemScan.sizes.'435' -ne 8192 -or $record.adspItemScan.status -ne 'complete' -or
    $record.adspItemScan.sizes.'443' -ne 64 -or $record.adspItemScan.sizes.'429' -ne 64 -or
    $record.scmCaps.status -ne 'probed' -or $record.scmCaps.availMask -ne '0x1FF' -or
    $record.scmCaps.pasMask -ne '0x0F' -or $record.scmCaps.queryErrors -ne 0 -or
    $record.mpAssignRoundtrip.status -ne 'passed' -or $record.mpAssignRoundtrip.assignedBytes -ne 0x280000 -or
    $record.pasPrep.cmdDbStatus -ne 'ok' -or !$record.pasPrep.modemIpccCallback) { throw 'Bad item scan result' }
$sampleWords[45] = 0
$sampleWords[46] = 0
$sampleWords[47] = [uint32]2147483648
$sampleWords[48] = [uint32]2147483648
$sampleWords[54] = 0
$sampleWords[55] = 1
$sampleWords[25] = 1
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted skipped ADSP scan with results'
} catch {
    if ($_.Exception.Message -ne 'Skipped ADSP item scan contains results') { throw }
}
$sampleWords[25] = 2
$sampleWords[13] = 1
$sampleWords[14] = 0
foreach ($index in 15..19) { $sampleWords[$index] = 0 }
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted ADSP scan without completed MPSS scan'
} catch {
    if ($_.Exception.Message -ne 'ADSP item scan did not follow a validated MPSS scan and partition') { throw }
}
$sampleWords[13] = 0
$sampleWords[14] = 512
$sampleWords[15] = 4096
$sampleWords[18] = 8192
$sampleWords[25] = 0
$sampleWords[45] = 0x1FF
$sampleWords[46] = 0x0F
$sampleWords[47] = 0
$sampleWords[48] = 0x1F
$sampleWords[54] = 0x280000
$sampleWords[55] = 0x100
$sampleWords[13] = 6
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted invalid scan status'
} catch {
    if ($_.Exception.Message -ne 'Invalid item scan status') { throw }
}
$sampleWords[13] = 0
$sampleWords[9] = 0xEC000
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted item scan from unexpected MPSS partition'
} catch {
    if ($_.Exception.Message -ne 'Completed item scan does not match the validated MPSS partition') { throw }
}
$sampleWords[9] = 0xEB000
$sampleWords[15] = 32
$sampleWords[16] = 0x4000
$sampleWords[17] = 0
$sampleWords[20] = 0
$sampleWords[21] = 0x100
$sampleWords[22] = 0x108
$sampleWords[23] = 0
$sampleWords[24] = 0
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
$record = Convert-ProbeRecord $sample 'test'
if ($record.glinkDescriptor.status -ne 'stable' -or $record.glinkDescriptor.txTail -ne 0x100 -or
    $record.glinkDescriptor.txHead -ne 0x108 -or $record.glinkDescriptor.rxTail -ne 0 -or
    $record.glinkDescriptor.rxHead -ne 0) { throw 'Bad stable GLINK descriptor result' }

$sampleWords[21] = 3
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted unaligned TX index'
} catch {
    if ($_.Exception.Message -ne 'TX indices are not 8-byte aligned') { throw }
}
$sampleWords[21] = 0x4000
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted TX index beyond FIFO length'
} catch {
    if ($_.Exception.Message -ne 'TX index is outside its FIFO') { throw }
}
$sampleWords[21] = 0x100
$sampleWords[20] = 3
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
$record = Convert-ProbeRecord $sample 'test'
if ($record.glinkDescriptor.status -ne 'unstable') { throw 'Bad unstable GLINK descriptor result' }
$sampleWords[20] = 0
$sampleWords[15] = 16
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted stable descriptor with invalid item 478 size'
} catch {
    if ($_.Exception.Message -ne 'Stable GLINK descriptor does not have a validated 32-byte item 478') { throw }
}
$sampleWords[15] = 32
$sampleWords[18] = 340
$sampleWords[19] = 340
$sampleWords[30] = 340
$sampleWords[31] = 340
$sampleWords[33] = 0
$sampleWords[34] = 0x8F
$sampleWords[35] = 0
$sampleWords[36] = 1
$sampleWords[37] = 0
$sampleWords[38] = 0x81
$sampleWords[39] = 0
$sampleWords[40] = 0
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
$record = Convert-ProbeRecord $sample 'test'
if ($record.smp2p.modemInbound435.status -ne 'valid' -or
    $record.smp2p.modemInbound435.flags -ne 0x8F -or
    $record.smp2p.modemOutbound428.flags -ne 1 -or
    $record.smp2p.adspInbound443.flags -ne 0x81 -or
    $record.smp2p.adspOutbound429.status -ne 'valid') {
    throw 'Bad SMP2P entry result'
}
$sampleWords[36] = 2
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted outbound SMP2P flags outside mask'
} catch {
    if ($_.Exception.Message -notlike '*allowed mask*modemOutbound428*') { throw }
}
$sampleWords[36] = 1
$sampleWords[35] = 4
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted unusable SMP2P entry with flags'
} catch {
    if ($_.Exception.Message -notlike '*contains flags*modemOutbound428*') { throw }
}
$sampleWords[35] = 0
$sampleWords[36] = 0
$sampleWords[19] = 339
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted valid SMP2P entry with wrong size'
} catch {
    if ($_.Exception.Message -notlike '*complete 340-byte item*modemOutbound428*') { throw }
}
$sampleWords[19] = 340
$sampleWords[33] = 7
$sampleWords[34] = 0
[Buffer]::BlockCopy($sampleWords, 0, $sample, 0, $sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted unknown SMP2P status'
} catch {
    if ($_.Exception.Message -ne 'Invalid SMP2P status for modemInbound435') { throw }
}
$sampleWords[33] = 0
$sampleWords[34] = 0
$sampleWords[18] = 340
$sampleWords[19] = 340
foreach ($case in @(@(0,640,0x101,0x05,0,0x1F,0x280000,0x100),@(2,0,0,0,[uint32]2147483648,[uint32]2147483648,0,1),@(3,639,0,0,[uint32]2147483648,[uint32]2147483648,0,1))) {
    $sampleWords[41]=$case[0]
    $sampleWords[42]=$case[1]
    $sampleWords[45]=$case[2]
    $sampleWords[46]=$case[3]
    $sampleWords[47]=$case[4]
    $sampleWords[48]=$case[5]
    $sampleWords[54]=$case[6]
    $sampleWords[55]=$case[7]
    [Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
    $record=Convert-ProbeRecord $sample 'test'
    if ($record.privateWindow.verifiedPages -ne $case[1]) { throw 'Incorrect page count' }
}
foreach ($case in @(@(0,639),@(0,641),@(1,0),@(2,1),@(3,640),@(4,0))) {
    $sampleWords[41]=$case[0]
    $sampleWords[42]=$case[1]
    $sampleWords[45]=0
    $sampleWords[46]=0
    $sampleWords[47]=[uint32]2147483648
    $sampleWords[48]=[uint32]2147483648
    $sampleWords[54]=0
    $sampleWords[55]=1
    [Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
    try {
        Convert-ProbeRecord $sample 'test'
        throw 'Accepted invalid layout result'
    } catch {
        if ($_.Exception.Message -ne 'Inconsistent private allocation result') { throw }
    }
}
$sampleWords[41]=0
$sampleWords[42]=640
$sampleWords[45]=0x1FF
$sampleWords[46]=0x0F
$sampleWords[47]=0
$sampleWords[48]=0x1F
$sampleWords[54]=0x280000
$sampleWords[55]=0x100
foreach ($mask in 0,1,3,7,15,31,63,127,255) {
    $sampleWords[43]=$mask
    [Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
    $record=Convert-ProbeRecord $sample 'test'
    $expectedCount = if ($mask -eq 0) { 0 } else { [Math]::Log($mask + 1, 2) }
    if ($record.replay.mask -ne ('0x{0:X2}' -f $mask) -or
        $record.replay.completedSteps.Count -ne $expectedCount -or
        $record.replay.passed -ne ($mask -eq 255)) {
        throw 'Incorrect replay result'
    }
    if ($mask -eq 255 -and
        ($record.replay.completedSteps -join ',') -ne 'hello,open,allocate,write,read,boundsReject,close,staleReject') {
        throw 'Replay step names or order are incorrect'
    }
}
foreach ($mask in 2,4,5,126,254,256,4294967295) {
    $sampleWords[43]=$mask
    [Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
    try {
        Convert-ProbeRecord $sample 'test'
        throw 'Accepted non-prefix replay mask'
    } catch {
        if ($_.Exception.Message -notlike 'Replay mask is not a cumulative prefix:*') { throw }
    }
}
$sampleWords[41]=2
$sampleWords[42]=0
$sampleWords[43]=1
$sampleWords[45]=0
$sampleWords[46]=0
$sampleWords[47]=[uint32]2147483648
$sampleWords[48]=[uint32]2147483648
$sampleWords[54]=0
$sampleWords[55]=1
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted replay without a verified window'
} catch {
    if ($_.Exception.Message -ne 'Replay result requires a verified private allocation') { throw }
}
$sampleWords[43]=0
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
$record=Convert-ProbeRecord $sample 'test'
if ($record.replay.passed -or $record.replay.completedSteps.Count -ne 0) {
    throw 'Zero replay mask was decoded incorrectly'
}
$sampleWords[41]=0
$sampleWords[42]=640
$sampleWords[43]=255
$sampleWords[45]=0x1FF
$sampleWords[46]=0x0F
$sampleWords[47]=0
$sampleWords[48]=0x1F
$sampleWords[54]=0x280000
$sampleWords[55]=0x100
foreach ($mask in 0,1,3,7,15,31) {
    $sampleWords[44]=$mask
    [Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
    $record=Convert-ProbeRecord $sample 'test'
    $expectedCount = if ($mask -eq 0) { 0 } else { [Math]::Log($mask + 1, 2) }
    if ($record.transport.mask -ne ('0x{0:X2}' -f $mask) -or
        $record.transport.completedSteps.Count -ne $expectedCount -or
        $record.transport.passed -ne ($mask -eq 31)) {
        throw 'Incorrect transport result'
    }
    if ($mask -eq 31 -and
        ($record.transport.completedSteps -join ',') -ne 'open,wrap,fragment,dispatch,close') {
        throw 'Transport step names or order are incorrect'
    }
}
foreach ($mask in 2,4,5,30,32,4294967295) {
    $sampleWords[44]=$mask
    [Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
    try {
        Convert-ProbeRecord $sample 'test'
        throw 'Accepted non-prefix transport mask'
    } catch {
        if ($_.Exception.Message -notlike 'Transport mask is not a cumulative prefix:*') { throw }
    }
}
$sampleWords[43]=127
$sampleWords[44]=1
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted transport without complete replay'
} catch {
    if ($_.Exception.Message -ne 'Transport result requires verified allocation and replay') { throw }
}
$sampleWords[43]=255
$sampleWords[41]=2
$sampleWords[42]=0
$sampleWords[45]=0
$sampleWords[46]=0
$sampleWords[47]=[uint32]2147483648
$sampleWords[48]=[uint32]2147483648
$sampleWords[54]=0
$sampleWords[55]=1
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted transport without verified allocation'
} catch {
    if ($_.Exception.Message -ne 'Replay result requires a verified private allocation') { throw }
}
$sampleWords[41]=0
$sampleWords[42]=640
$sampleWords[43]=255
$sampleWords[44]=31
$sampleWords[45]=0x200
$sampleWords[46]=0
$sampleWords[47]=0
$sampleWords[48]=[uint32]2147483648
$sampleWords[54]=0
$sampleWords[55]=0
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted unknown SCM avail bits'
} catch {
    if ($_.Exception.Message -notlike 'SCM availability mask contains unknown bits:*') { throw }
}
$sampleWords[45]=0x01
$sampleWords[46]=0x01
$sampleWords[48]=0x1F
$sampleWords[54]=0x280000
$sampleWords[55]=0x100
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted PAS mask without PAS_IS_SUPPORTED'
} catch {
    if ($_.Exception.Message -ne 'SCM PAS results require PAS_IS_SUPPORTED availability') { throw }
}
$sampleWords[45]=0x101
$sampleWords[46]=0x00
$sampleWords[48]=0x20
$sampleWords[54]=0x280000
$sampleWords[55]=0x100
[Buffer]::BlockCopy($sampleWords,0,$sample,0,$sample.Length)
try {
    Convert-ProbeRecord $sample 'test'
    throw 'Accepted unknown MP_ASSIGN step bits'
} catch {
    if ($_.Exception.Message -notlike 'MP_ASSIGN step mask contains unknown bits:*') { throw }
}
Write-Output 'ZIP, pinned signature, PE digest, dry-run and ProbeV14 record checks passed'
