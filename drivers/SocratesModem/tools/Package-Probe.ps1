[CmdletBinding()]
param(
    [Parameter(Mandatory)][Security.SecureString]$Password,
    [string]$SignTool = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\signtool.exe'
)
$ErrorActionPreference = 'Stop'
$out = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..\out')).Path
$build = Join-Path $out 'SocratesModem\v14-build'
$report = Get-Content -Raw -LiteralPath (Join-Path $build 'build-report.json') | ConvertFrom-Json
$inputSys = Join-Path $build 'SocratesModem.sys'
if ((Get-FileHash -LiteralPath $inputSys).Hash -ne $report.sha256) { throw 'Unsigned artifact mismatch' }
foreach ($entry in $report.sources.PSObject.Properties) {
    $source = Join-Path $PSScriptRoot ('..\src\' + $entry.Name)
    if ((Get-FileHash -LiteralPath $source).Hash -ne $entry.Value) { throw "Rebuild required for $source" }
}
$dir = Join-Path $out 'SocratesModem\probe-v14'
New-Item -ItemType Directory -Path $dir -Force | Out-Null
$sys = Join-Path $dir 'SocratesPasPrepProbe.sys'
$test = Join-Path $dir 'Test-SocratesModem.ps1'
Copy-Item -LiteralPath $inputSys -Destination $sys
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Test-SocratesModem.ps1') -Destination $test
$secret = [System.Net.NetworkCredential]::new('', $Password)
try {
    & $SignTool sign /fd SHA256 /f (Join-Path $out 'socrates_test.pfx') /p $secret.Password $sys
    if ($LASTEXITCODE -ne 0) { throw 'Driver signing failed' }
} finally {
    $secret = $null
}
$signature = Get-AuthenticodeSignature -LiteralPath $sys
if ($signature.SignerCertificate.Thumbprint -ne '9698193173D10F3205F7CBD9E83EE9E4D66EBBA3') {
    throw 'Unexpected signer'
}
$manifest = Join-Path $dir 'SHA256SUMS'
Get-FileHash -LiteralPath $sys,$test | ForEach-Object {
    $_.Hash.ToLowerInvariant() + '  ' + [IO.Path]::GetFileName($_.Path)
} | Set-Content -LiteralPath $manifest -Encoding ASCII
& $test
Compress-Archive -LiteralPath $sys,$test,$manifest -DestinationPath ($dir + '.zip') -Force
