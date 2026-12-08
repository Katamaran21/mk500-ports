param(
    [string]$VisualStudioRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8',
    [string]$Image = 'D:\DownloadNEW\wincemk500\wm5\build\WM5-A0.bin',
    [string]$OutputDirectory,
    [ValidatePattern('^[a-z0-9_-]+$')][string]$ReportPrefix = 'loader'
)
$ErrorActionPreference = 'Stop'
$wm5Root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$vcRoot = Join-Path $VisualStudioRoot 'VC'
$outRoot = Join-Path $wm5Root 'loader\out'
if ($OutputDirectory) { $outRoot = [IO.Path]::GetFullPath($OutputDirectory) }
$hostRoot = Join-Path $outRoot 'host'
$imagePath = (Resolve-Path -LiteralPath $Image).Path
New-Item -ItemType Directory -Path $hostRoot -Force | Out-Null
$oldPath = $env:PATH
$oldInclude = $env:INCLUDE
$oldLib = $env:LIB
try {
    $env:PATH = "$vcRoot\bin;$VisualStudioRoot\Common7\IDE;$oldPath"
    $env:INCLUDE = "$vcRoot\include;$vcRoot\PlatformSDK\Include"
    $env:LIB = "$vcRoot\lib;$vcRoot\PlatformSDK\Lib"
    Push-Location $hostRoot
    try {
        & "$vcRoot\bin\cl.exe" /nologo /TC /O2 /W4 /MT /D_CRT_SECURE_NO_DEPRECATE "/I$outRoot" `
            "/Fe$hostRoot\test_image.exe" (Join-Path $wm5Root 'loader\test_image.c') (Join-Path $wm5Root 'loader\image.c')
        if ($LASTEXITCODE -ne 0) { throw 'Native WM5 loader test compilation failed.' }
        & "$hostRoot\test_image.exe" $imagePath (Join-Path $hostRoot 'page-move-fixture.bin')
        if ($LASTEXITCODE -ne 0) { throw 'WM5 parser or page-plan checks failed.' }
        $report = [ordered]@{
            passed = $true
            tested_utc = [DateTime]::UtcNow.ToString('o')
            physical_device_boot_verified = $false
            image_sha256 = (Get-FileHash -LiteralPath $imagePath -Algorithm SHA256).Hash.ToLowerInvariant()
            parser_source_sha256 = (Get-FileHash -LiteralPath (Join-Path $wm5Root 'loader\image.c') -Algorithm SHA256).Hash.ToLowerInvariant()
            test_source_sha256 = (Get-FileHash -LiteralPath (Join-Path $wm5Root 'loader\test_image.c') -Algorithm SHA256).Hash.ToLowerInvariant()
            checks = @('WM5 entry accepted; old CE6 entry rejected', 'streaming load and exact SHA256 binding',
                'malformed BIN records rejected', '64 MiB RAM and PFN bounds', 'fragmented pages and relocation cycles',
                '512 KiB control block crossing a MiB boundary preserved', 'scratch and move-table bounds',
                'CE5 kernel and WM5 GWES/shell module checks')
        }
        $report | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $wm5Root ('reports\' + $ReportPrefix + '-host-validation.json')) -Encoding UTF8
    } finally { Pop-Location }
} finally { $env:PATH=$oldPath; $env:INCLUDE=$oldInclude; $env:LIB=$oldLib }
