param([string]$BuildRoot = '')
$ErrorActionPreference = 'Stop'
$AndroidRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$ProjectRoot = (Resolve-Path -LiteralPath (Join-Path $AndroidRoot '..')).Path
$VcRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8\VC'
$IdeRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8\Common7\IDE'
$BuildDirectory = if ($BuildRoot) { [System.IO.Path]::GetFullPath($BuildRoot) } else { Join-Path $AndroidRoot 'build' }
$HostRoot = Join-Path $BuildDirectory 'host'
New-Item -ItemType Directory -Path $HostRoot -Force | Out-Null
$OriginalPath = $env:PATH
$OriginalInclude = $env:INCLUDE
$OriginalLib = $env:LIB
try {
    $env:PATH = "$VcRoot\bin;$IdeRoot;$OriginalPath"
    $env:INCLUDE = "$VcRoot\include;$VcRoot\PlatformSDK\Include"
    $env:LIB = "$VcRoot\lib;$VcRoot\PlatformSDK\Lib"
    Push-Location $HostRoot
    try {
        & "$VcRoot\bin\cl.exe" /nologo /TC /O2 /W4 /MT /D_CRT_SECURE_NO_DEPRECATE "/I$BuildDirectory\loader" `
            "/I$AndroidRoot\loader" "/I$ProjectRoot\loader" "/I$AndroidRoot\shared" "/Fe$HostRoot\test_pages.exe" `
            "$AndroidRoot\loader\test_pages.c" "$AndroidRoot\loader\pages.c" "$ProjectRoot\loader\image.c"
        if ($LASTEXITCODE -ne 0) { throw 'Native relocation test compilation failed.' }
        $TestOutput = & "$HostRoot\test_pages.exe" "$BuildDirectory\kernel.zImage" "$HostRoot\page-move-fixture.bin"
        $TestExitCode = $LASTEXITCODE
        $TestOutput | Set-Content -LiteralPath (Join-Path $BuildDirectory 'native-relocation-test.log') -Encoding UTF8
        $TestOutput | Write-Output
        if ($TestExitCode -ne 0) { throw 'Linux relocation tests failed.' }
    } finally { Pop-Location }
} finally { $env:PATH=$OriginalPath; $env:INCLUDE=$OriginalInclude; $env:LIB=$OriginalLib }
& python (Join-Path $PSScriptRoot 'test_trampoline.py') --build-dir $BuildDirectory
if ($LASTEXITCODE -ne 0) { throw 'Compiled ARM relocation test failed.' }
