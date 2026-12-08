$ErrorActionPreference = 'Stop'
$ProjectRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$VcRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8\VC'
$IdeRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8\Common7\IDE'
$OutputRoot = Join-Path $ProjectRoot 'loader\out'
$HostRoot = Join-Path $OutputRoot 'host'
New-Item -ItemType Directory -Path $HostRoot -Force | Out-Null
$OldPath = $env:PATH
$OldInclude = $env:INCLUDE
$OldLib = $env:LIB
try {
    $env:PATH = "$VcRoot\bin;$IdeRoot;$OldPath"
    $env:INCLUDE = "$VcRoot\include;$VcRoot\PlatformSDK\Include"
    $env:LIB = "$VcRoot\lib;$VcRoot\PlatformSDK\Lib"
    Push-Location $HostRoot
    try {
        & "$VcRoot\bin\cl.exe" /nologo /TC /O2 /W4 /MT /D_CRT_SECURE_NO_DEPRECATE "/I$OutputRoot" `
            "/Fe$HostRoot\test_image.exe" (Join-Path $ProjectRoot 'loader\test_image.c') (Join-Path $ProjectRoot 'loader\image.c')
        if ($LASTEXITCODE -ne 0) { throw 'Native image validation test build failed.' }
        & (Join-Path $HostRoot 'test_image.exe') (Join-Path $ProjectRoot 'ce6\OSDesigns\MK500RAM\RelDir\SYMBOLMK500_ARMV4I_Retail\nk.bin') `
          (Join-Path $HostRoot 'page-move-fixture.bin')
        if ($LASTEXITCODE -ne 0) { throw 'CEBOOT image validation tests failed.' }
        $ImagePath = Join-Path $ProjectRoot 'ce6\OSDesigns\MK500RAM\RelDir\SYMBOLMK500_ARMV4I_Retail\nk.bin'
        $Validation = [ordered]@{
            passed = $true
            tested_utc = [DateTime]::UtcNow.ToString('o')
            image_sha256 = (Get-FileHash -LiteralPath $ImagePath -Algorithm SHA256).Hash.ToLowerInvariant()
            parser_source_sha256 = (Get-FileHash -LiteralPath (Join-Path $ProjectRoot 'loader\image.c') -Algorithm SHA256).Hash.ToLowerInvariant()
            test_source_sha256 = (Get-FileHash -LiteralPath (Join-Path $ProjectRoot 'loader\test_image.c') -Algorithm SHA256).Hash.ToLowerInvariant()
            checks = @('fragmented pinned pages', 'overlapping page chains and cycles', 'ARM byte-address PFNs and in-place normalization',
                       'compact 8-/12-bit PFNs', 'PFN alignment, bounds and overflow reject', 'aliased pinned pages reject',
                       'page moves preserve control memory', 'streaming load matches flat ROM', 'incremental SHA256', 'exact image binding',
                       'malformed BIN rejects', 'staging buffer bounds', '64 MiB physical RAM bounds',
                       'CE6 kernel and standard Explorer module checks')
        }
        [IO.File]::WriteAllText((Join-Path $ProjectRoot 'reports\ceboot-loader-validation.json'),
                               ($Validation | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding($false)))
        Write-Host "Validated image SHA256: $($Validation.image_sha256)"
    } finally { Pop-Location }
} finally { $env:PATH=$OldPath; $env:INCLUDE=$OldInclude; $env:LIB=$OldLib }
