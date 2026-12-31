param(
    [string]$Src = "en1_app.c",
    [string]$Out = "en1_app"
)
$sdk = Split-Path -Parent $MyInvocation.MyCommand.Path
$zig = Join-Path (Split-Path -Parent $sdk) "tools\zig\zig.exe"
$srcPath = if ([System.IO.Path]::IsPathRooted($Src)) { $Src } else { Join-Path $sdk $Src }
$outPath = if ([System.IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $sdk $Out }

# Exact verified HU_ENTRYNAV (Tegra 2) ABI: ARMv7 Cortex-A9, VFPv3-D16 (NO NEON!), glibc 2.15, hard-float
& $zig cc `
    -target arm-linux-gnueabihf.2.15 `
    -mcpu=cortex_a9 `
    -mfpu=vfpv3-d16 `
    -O2 -Wall `
    -o $outPath `
    $srcPath `
    -ldl -lpthread -lm
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "Built $outPath ($((Get-Item $outPath).Length) bytes) for HU_ENTRYNAV (Cortex-A9 VFPv3-D16 glibc 2.15)"
