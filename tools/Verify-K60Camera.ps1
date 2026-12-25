<#
.SYNOPSIS
    Verifies SM8550-WoA-Camera installation health, DMA slot count, _PLD persistence, extended controls, and optional 1080p FPS.
#>
param(
    [switch]$Bench1080,
    [int]$SensorIndex = 0,
    [int]$Frames = 60
)

$ErrorActionPreference = "Stop"
$Dir = "C:\K60CamHal"
$Cli = Join-Path $Dir "k60camhal_cli.exe"
$Reg = Join-Path $Dir "k60cam_reg.exe"

if (-not (Test-Path $Cli) -or -not (Test-Path $Reg)) {
    throw "K60CamHal binaries not found under $Dir. Run Install-K60Camera.ps1 first."
}

Write-Host "=== [1/4] Kernel HAL Status (expect slots=3 smmu=0x00000000 drop=0) ===" -ForegroundColor Cyan
& $Cli status

Write-Host "`n=== [2/4] Registered Windows Media Foundation Cameras ===" -ForegroundColor Cyan
& $Reg list

Write-Host "`n=== [3/4] Physical Device Location (_PLD) ===" -ForegroundColor Cyan
& $Reg pld

Write-Host "`n=== [4/4] Extended Controls Self-Test (Sensor $SensorIndex) ===" -ForegroundColor Cyan
& $Reg ext $SensorIndex

if ($Bench1080) {
    Write-Host "`n=== [BONUS] 1080p Live Capture Benchmark (Sensor $SensorIndex, $Frames frames) ===" -ForegroundColor Cyan
    & $Reg test1080 $SensorIndex $Frames
}
