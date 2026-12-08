param(
    [string]$VisualStudioRoot = 'D:\spore-decomp\Spore_Decomp\Microsoft Visual Studio 8',
    [string]$Image = 'D:\DownloadNEW\wincemk500\wm5\build\WM5-A0.bin',
    [string]$OutputDirectory,
    [ValidateSet('A1','A2','A3','A4','A5')][string]$Version,
    [switch]$Touch,
    [switch]$CheckOnly
)
$ErrorActionPreference = 'Stop'
if (!$Version) { $Version = if ($Touch) { 'A2' } else { 'A1' } }
if ($Version -in @('A3','A4','A5') -and !$Touch) { throw 'A3/A4/A5 require the existing touch/calibration profile.' }
$wm5Root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$projectRoot = Split-Path -Parent $wm5Root
$compilerRoot = Join-Path $VisualStudioRoot 'VC\ce\bin\x86_arm'
$sdkInclude = Join-Path $VisualStudioRoot 'SmartDevices\SDK\PocketPC2003\Include'
$crtInclude = Join-Path $VisualStudioRoot 'VC\ce\include'
$sourceRoot = Join-Path $wm5Root 'loader'
$outRoot = Join-Path $sourceRoot 'out'
if ($OutputDirectory) { $outRoot = [IO.Path]::GetFullPath($OutputDirectory) }
New-Item -ItemType Directory -Path $outRoot -Force | Out-Null
& python (Join-Path $PSScriptRoot 'bind_loader_image.py') $Image --output $outRoot
if ($LASTEXITCODE -ne 0) { throw 'WM5 image binding failed.' }
$oldPath = $env:PATH
try {
    $env:PATH = "$compilerRoot;$VisualStudioRoot\Common7\IDE;$oldPath"
    $library = Join-Path $outRoot 'coredll.lib'
    & "$compilerRoot\lib.exe" /nologo /machine:THUMB "/def:$sourceRoot\coredll.def" "/out:$library"
    if ($LASTEXITCODE -ne 0) { throw 'WM5 loader import-library build failed.' }
    $defines = @('/DARM','/D_ARM_','/DARMV4I','/DUNDER_CE','/DWIN32','/DUNICODE','/D_UNICODE','/D_WIN32_WCE=0x500')
    if ($Touch) { $defines += '/DMK500_WM5_TOUCH_BUILD' }
    if ($Version -eq 'A3') { $defines += '/DMK500_WM5_SYSTEM_BUILD' }
    if ($Version -in @('A4','A5')) { $defines += '/DMK500_WM5_SYSTEM_BUILD'; $defines += '/DMK500_WM5_DEVICE_BUILD' }
    if ($Version -eq 'A5') { $defines += '/DMK500_WM5_EXTENDED_BUILD' }
    $suffix = if ($CheckOnly) { '-check' } else { '' }
    if ($CheckOnly) { $defines += '/DMK500_CHECK_ONLY' }
    $objects = @()
    foreach ($name in @('ceboot','image')) {
        $object = Join-Path $outRoot ($name + $suffix + '.obj')
        & "$compilerRoot\cl.exe" /nologo /c /TC /O1 /W4 /GS- /QRarch4T /QRinterwork-return @defines `
            "/I$sdkInclude" "/I$crtInclude" "/I$projectRoot\shared" "/I$outRoot" "/Fo$object" "$sourceRoot\$name.c"
        if ($LASTEXITCODE -ne 0) { throw "WM5 loader compilation failed: $name" }
        $objects += $object
    }
    $assembly = Join-Path $outRoot 'trampoline.obj'
    & "$compilerRoot\armasm.exe" -nologo -coff -arch 4T "$sourceRoot\trampoline.s" $assembly
    if ($LASTEXITCODE -ne 0) { throw 'WM5 PXA270 handoff assembly failed.' }
    $objects += $assembly
    $name = if ($CheckOnly) { 'WM5CHECK' } else { 'WM5BOOT' }
    & "$compilerRoot\link.exe" /nologo /machine:THUMB /subsystem:windowsce,5.00 /entry:WinMain /nodefaultlib `
        /base:0x100000 /stack:0x40000,0x4000 /opt:ref /opt:icf "/map:$outRoot\$name.map" "/out:$outRoot\$name.EXE" @objects $library
    if ($LASTEXITCODE -ne 0) { throw 'WM5 loader link failed.' }
    $metadata = [ordered]@{
        name = $name
        CheckOnly = [bool]$CheckOnly
        Touch = [bool]$Touch
        Version = $Version
        laboratory_only = $false
        image_sha256 = (Get-FileHash -LiteralPath $Image -Algorithm SHA256).Hash.ToLowerInvariant()
        executable_sha256 = (Get-FileHash -LiteralPath "$outRoot\$name.EXE" -Algorithm SHA256).Hash.ToLowerInvariant()
        expected_header_sha256 = (Get-FileHash -LiteralPath "$outRoot\expected_image.h" -Algorithm SHA256).Hash.ToLowerInvariant()
        built_utc = [DateTime]::UtcNow.ToString('o')
        sources = @(@("$sourceRoot\ceboot.c", "$sourceRoot\image.c", "$sourceRoot\image.h",
                       "$sourceRoot\trampoline.s", "$sourceRoot\coredll.def", "$projectRoot\shared\mk500_handoff.h") |
            ForEach-Object { @{path=$_; sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()} })
    }
    $metadata | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$outRoot\$name-build.json" -Encoding UTF8
    Get-FileHash -LiteralPath "$outRoot\$name.EXE" -Algorithm SHA256
} finally { $env:PATH = $oldPath }
