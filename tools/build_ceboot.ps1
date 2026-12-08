param(
    [string]$VisualStudioRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8',
    [switch]$Lab,
    [switch]$CheckOnly
)
$ErrorActionPreference = 'Stop'
$ProjectRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$CompilerDir = Join-Path $VisualStudioRoot 'VC\ce\bin\x86_arm'
$SdkInclude = Join-Path $VisualStudioRoot 'SmartDevices\SDK\PocketPC2003\Include'
$CrtInclude = Join-Path $VisualStudioRoot 'VC\ce\include'
$IdeDir = Join-Path $VisualStudioRoot 'Common7\IDE'
$SourceRoot = Join-Path $ProjectRoot 'loader'
$OutputRoot = Join-Path $SourceRoot 'out'
New-Item -ItemType Directory -Path $OutputRoot -Force | Out-Null
& python (Join-Path $PSScriptRoot 'bind_ceboot_image.py')
if ($LASTEXITCODE -ne 0) { throw 'The CE6 image binding failed.' }
$OldPath = $env:PATH
try {
    $env:PATH = "$CompilerDir;$IdeDir;$OldPath"
    $Library = Join-Path $OutputRoot 'coredll.lib'
    & (Join-Path $CompilerDir 'lib.exe') /nologo /machine:THUMB "/def:$SourceRoot\coredll.def" "/out:$Library"
    if ($LASTEXITCODE -ne 0) { throw 'Import library build failed.' }
    $ObjectSuffix = if ($CheckOnly -and $Lab) { '-checklab' } elseif ($CheckOnly) { '-check' } elseif ($Lab) { '-lab' } else { '' }
    $Defines = @('/DARM','/D_ARM_','/DARMV4I','/DUNDER_CE','/DWIN32','/DUNICODE','/D_UNICODE','/D_WIN32_WCE=0x500')
    if ($Lab) { $Defines += '/DMK500_LAB_AUTORUN' }
    if ($CheckOnly) { $Defines += '/DMK500_CHECK_ONLY' }
    $Objects = @()
    foreach ($Name in @('ceboot','image')) {
        $Object = Join-Path $OutputRoot ($Name + $ObjectSuffix + '.obj')
        & (Join-Path $CompilerDir 'cl.exe') /nologo /c /TC /O1 /W4 /GS- /QRarch4T /QRinterwork-return `
            @Defines "/I$SdkInclude" "/I$CrtInclude" "/I$ProjectRoot\shared" "/I$OutputRoot" "/Fo$Object" (Join-Path $SourceRoot ($Name + '.c'))
        if ($LASTEXITCODE -ne 0) { throw "$Name compilation failed." }
        $Objects += $Object
    }
    $Assembly = Join-Path $OutputRoot 'trampoline.obj'
    & (Join-Path $CompilerDir 'armasm.exe') -coff -arch 4T (Join-Path $SourceRoot 'trampoline.s') $Assembly
    if ($LASTEXITCODE -ne 0) { throw 'PXA270 trampoline assembly failed.' }
    $Objects += $Assembly
    $Name = if ($CheckOnly -and $Lab) { 'CECHECKLAB' } elseif ($CheckOnly) { 'CECHECK' } elseif ($Lab) { 'CEBOOTLAB' } else { 'CEBOOT' }
    $Executable = Join-Path $OutputRoot ($Name + '.EXE')
    & (Join-Path $CompilerDir 'link.exe') /nologo /machine:THUMB /subsystem:windowsce,5.00 /entry:WinMain `
        /nodefaultlib /base:0x100000 /stack:0x40000,0x4000 /opt:ref /opt:icf `
        "/map:$OutputRoot\$Name.map" "/out:$Executable" @Objects $Library
    if ($LASTEXITCODE -ne 0) { throw 'CEBOOT link failed.' }
    Write-Host "Built $Executable"
    Get-FileHash -LiteralPath $Executable -Algorithm SHA256
} finally { $env:PATH = $OldPath }
