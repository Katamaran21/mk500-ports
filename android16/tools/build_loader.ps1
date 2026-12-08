param(
    [string]$VisualStudioRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8',
    [string]$BuildRoot = '',
    [ValidateSet('bringup','init','gui')][string]$Profile = 'bringup'
)
$ErrorActionPreference = 'Stop'
$AndroidRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$ProjectRoot = (Resolve-Path -LiteralPath (Join-Path $AndroidRoot '..')).Path
$CompilerDir = Join-Path $VisualStudioRoot 'VC\ce\bin\x86_arm'
$SdkInclude = Join-Path $VisualStudioRoot 'SmartDevices\SDK\PocketPC2003\Include'
$CrtInclude = Join-Path $VisualStudioRoot 'VC\ce\include'
$IdeDir = Join-Path $VisualStudioRoot 'Common7\IDE'
$SourceRoot = Join-Path $AndroidRoot 'loader'
$BuildDirectory = if ($BuildRoot) { [System.IO.Path]::GetFullPath($BuildRoot) } else { Join-Path $AndroidRoot 'build' }
$OutputRoot = Join-Path $BuildDirectory 'loader'
New-Item -ItemType Directory -Path $OutputRoot -Force | Out-Null
& python (Join-Path $PSScriptRoot 'make_trampoline.py')
if ($LASTEXITCODE -ne 0) { throw 'Linux trampoline generation failed.' }
& python (Join-Path $PSScriptRoot 'bind_kernel.py') --build-dir $BuildDirectory --profile $Profile
if ($LASTEXITCODE -ne 0) { throw 'Linux image binding failed.' }
$OriginalPath = $env:PATH
try {
    $env:PATH = "$CompilerDir;$IdeDir;$OriginalPath"
    $Library = Join-Path $OutputRoot 'coredll.lib'
    & (Join-Path $CompilerDir 'lib.exe') /nologo /machine:THUMB "/def:$ProjectRoot\loader\coredll.def" "/out:$Library"
    if ($LASTEXITCODE -ne 0) { throw 'Import library build failed.' }
    $Defines = @('/DARM','/D_ARM_','/DARMV4I','/DUNDER_CE','/DWIN32','/DUNICODE','/D_UNICODE','/D_WIN32_WCE=0x500')
    $Assembly = Join-Path $OutputRoot 'trampoline.obj'
    & (Join-Path $CompilerDir 'armasm.exe') -coff -arch 4T (Join-Path $SourceRoot 'trampoline.s') $Assembly
    if ($LASTEXITCODE -ne 0) { throw 'Linux trampoline assembly failed.' }
    foreach ($Variant in @('ANDROID','ANDCHECK')) {
        $VariantDefines = $Defines
        if ($Variant -eq 'ANDCHECK') { $VariantDefines += '/DMK500_CHECK_ONLY' }
        $Objects = @()
        foreach ($Name in @('andboot','pages','image')) {
            $Object = Join-Path $OutputRoot "$Name-$Variant.obj"
            $Source = if ($Name -eq 'image') { Join-Path $ProjectRoot 'loader\image.c' } else { Join-Path $SourceRoot "$Name.c" }
            & (Join-Path $CompilerDir 'cl.exe') /nologo /c /TC /O1 /W4 /GS- /QRarch4T /QRinterwork-return `
                @VariantDefines "/I$SdkInclude" "/I$CrtInclude" "/I$ProjectRoot\loader" "/I$AndroidRoot\shared" "/I$OutputRoot" "/Fo$Object" $Source
            if ($LASTEXITCODE -ne 0) { throw "$Name compilation failed." }
            $Objects += $Object
        }
        $Objects += $Assembly
        $Executable = Join-Path $OutputRoot "$Variant.EXE"
        & (Join-Path $CompilerDir 'link.exe') /nologo /machine:THUMB /subsystem:windowsce,5.00 /entry:WinMain `
            /nodefaultlib /base:0x100000 /stack:0x40000,0x4000 /opt:ref /opt:icf `
            "/map:$OutputRoot\$Variant.map" "/out:$Executable" @Objects $Library
        if ($LASTEXITCODE -ne 0) { throw "$Variant link failed." }
        Write-Host "Built $Executable"
    }
} finally { $env:PATH = $OriginalPath }
