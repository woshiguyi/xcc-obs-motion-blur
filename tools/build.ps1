# 相处 开源免费版：编译 xcc-obs-motion-blur.dll 和 相处OBS实时动态模糊-Setup.exe 并整理发布文件夹。
# 没有卡密验证；着色器 flow-blur.effect 以明文随插件发布。
#   powershell -ExecutionPolicy Bypass -File tools\build.ps1 [-ObsDll <obs.dll>] [-CMake <cmake.exe>] [-Zip]
# Output: portable\相处OBS实时动态模糊-<version>-开源版\  相处OBS实时动态模糊-Setup.exe (plugin and guide packed inside)
#         + 环境检测.bat / 卸载.bat / 收集日志.bat
#         -Zip: also portable\相处OBS实时动态模糊-<version>-open-source.zip
param(
    [string]$ObsDll = 'C:\DLSS5-dev\external\OBS-Studio-28.0\bin\64bit\obs.dll',
    [string]$CMake = 'cmake',
    [string]$ObsSourceDir = '',
    [string]$Qt6DepsDir = '',
    [string]$WebView2Dir = '',
    [string]$Config = 'Release',
    [switch]$Zip
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..')
# 版本号只写在 plugin\CMakeLists.txt 一个地方：插件、着色器钥匙（每个版本一把）和安装包名字都用它
if ([IO.File]::ReadAllText((Join-Path $root 'plugin\CMakeLists.txt')) -notmatch 'project\(\S+ VERSION (\d+\.\d+\.\d+)') { throw 'no VERSION in plugin\CMakeLists.txt' }
$version = $Matches[1]
if (-not (Test-Path $ObsDll)) { throw "obs.dll not found: $ObsDll" }
if (-not (Get-Command $CMake -ErrorAction SilentlyContinue) -and -not (Test-Path $CMake)) { throw "cmake not found: $CMake" }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vsVer = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion
$vsMajor = [int]($vsVer.Split('.')[0])
$generator = switch ($vsMajor) { 17 { 'Visual Studio 17 2022' } 18 { 'Visual Studio 18 2026' } default { "Visual Studio $vsMajor" } }
Write-Host "VS $vsVer -> generator $generator"
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

$build = Join-Path $root 'build'
New-Item -ItemType Directory -Force $build | Out-Null

# obs.lib from obs.dll
$def = Join-Path $build 'obs.def'
$names = foreach ($line in (& dumpbin /nologo /exports $ObsDll)) {
    if ($line -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]{8}\s+(\S+)') { $Matches[1] }
}
@('LIBRARY obs', 'EXPORTS') + $names | Set-Content -Encoding ascii $def
$obsLib = Join-Path $build 'obs.lib'
& lib /nologo /machine:x64 "/def:$def" "/out:$obsLib"
if ($LASTEXITCODE -or -not (Test-Path $obsLib)) { throw 'lib.exe could not make obs.lib' }

$pluginArgs = @('-S', (Join-Path $root 'plugin'), '-B', $build, '-G', $generator, '-A', 'x64', "-DOBS_IMPORT_LIB=$obsLib")
if ($ObsSourceDir) { $pluginArgs += "-DOBS_SOURCE_DIR=$ObsSourceDir" }
if ($Qt6DepsDir) { $pluginArgs += "-DQT6_DEPS_DIR=$Qt6DepsDir" }
& $CMake @pluginArgs
if ($LASTEXITCODE) { throw 'configure failed' }
& $CMake --build $build --config $Config -- /m /v:minimal
if ($LASTEXITCODE) { throw 'build failed' }

# installer (WebView2; UI from installer\ui embedded as resources)
$setupBuild = Join-Path $root 'build-installer'
$setupArgs = @('-S', (Join-Path $root 'installer'), '-B', $setupBuild, '-G', $generator, '-A', 'x64')
if ($WebView2Dir) { $setupArgs += "-DWEBVIEW2_DIR=$WebView2Dir" }
& $CMake @setupArgs
if ($LASTEXITCODE) { throw 'installer configure failed' }
& $CMake --build $setupBuild --config $Config -- /m /v:minimal
if ($LASTEXITCODE) { throw 'installer build failed' }

# Release folder: only 相处OBS实时动态模糊-Setup.exe and three bat files. The plugin files
# (same layout as an OBS install folder) and the user guide are packed into the
# end of the exe; the installer unpacks them into a temp folder when installing
# (format described in installer\src\main.cpp).
function Add-Payload([string]$exe, [object[]]$entries) {
    $fs = [IO.File]::Open($exe, 'Open', 'ReadWrite')
    try {
        [void]$fs.Seek(0, 'End')
        $base = $fs.Position
        $index = New-Object IO.MemoryStream
        $iw = New-Object IO.BinaryWriter($index)
        $iw.Write([uint32]$entries.Count)
        foreach ($e in $entries) {
            $offset = $fs.Position - $base
            $in = [IO.File]::OpenRead($e.Path)
            try { $in.CopyTo($fs); $length = $in.Length } finally { $in.Dispose() }
            $name = [Text.Encoding]::Unicode.GetBytes($e.Name)
            $iw.Write([uint16]($name.Length / 2)); $iw.Write($name); $iw.Write([uint64]$offset); $iw.Write([uint64]$length)
        }
        $iw.Flush()
        $indexStart = $fs.Position
        $index.WriteTo($fs)
        $tail = New-Object IO.BinaryWriter($fs)
        $tail.Write([Text.Encoding]::ASCII.GetBytes('XCCPAYL1')); $tail.Write([uint64]$base); $tail.Write([uint64]$indexStart)
        $tail.Flush()
    } finally { $fs.Dispose() }
}
$out = Join-Path $root "portable\相处OBS实时动态模糊-$version-开源版"
if (Test-Path -LiteralPath $out) { Remove-Item -Recurse -Force -LiteralPath $out }
New-Item -ItemType Directory -Force $out | Out-Null
# the plugin as it goes into the OBS folder (staged in build\stage, then packed)
$plugin = Join-Path $build 'stage\复制到OBS文件夹'
if (Test-Path -LiteralPath $plugin) { Remove-Item -Recurse -Force -LiteralPath $plugin }
$bin = Join-Path $plugin 'obs-plugins\64bit'
$data = Join-Path $plugin 'data\obs-plugins\xcc-obs-motion-blur'
New-Item -ItemType Directory -Force $bin, $data | Out-Null
Copy-Item (Join-Path $build "$Config\xcc-obs-motion-blur.dll") $bin
Copy-Item -Recurse (Join-Path $root 'plugin\data\*') $data
# 开源版：着色器 flow-blur.effect 以明文发布（上面已随 plugin\data 复制），不加密。
# the guide also ships inside the plugin: "使用教程" in the filter's panel opens it
Copy-Item (Join-Path $root 'package\使用说明.txt') $data
$entries = New-Object System.Collections.Generic.List[object]
foreach ($file in Get-ChildItem -LiteralPath $plugin -Recurse -File) {
    $entries.Add(@{ Name = '复制到OBS文件夹\' + $file.FullName.Substring($plugin.Length + 1); Path = $file.FullName })
}
foreach ($doc in '使用说明.txt', '用户协议.txt', 'LICENSE', '修改说明.md') {
    $p = Join-Path $root $doc
    if (Test-Path -LiteralPath $p) { $entries.Add(@{ Name = $doc; Path = $p }); continue }
    $p = Join-Path $root "package\$doc"
    if (Test-Path -LiteralPath $p) { $entries.Add(@{ Name = $doc; Path = $p }) }
}
$setup = Join-Path $out '相处OBS实时动态模糊-Setup.exe'
Copy-Item (Join-Path $setupBuild "$Config\相处OBS实时动态模糊-Setup.exe") $setup
Add-Payload $setup $entries.ToArray()
Write-Host "payload: $($entries.Count) files packed into $setup ($([math]::Round((Get-Item -LiteralPath $setup).Length / 1MB, 1)) MB)"
foreach ($doc in 'LICENSE', '修改说明.md') { $p = Join-Path $root $doc; if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p $out } }
& (Join-Path $PSScriptRoot 'make-bats.ps1') -Out $out
Write-Host "portable: $out"

if ($Zip) {
    $zipPath = Join-Path $root "portable\相处OBS实时动态模糊-$version-open-source.zip"
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -Force -LiteralPath $zipPath }
    # Entries in UTF-8 with "/" separators (Windows Explorer, 7-Zip and Bandizip read them).
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Create, [Text.Encoding]::UTF8)
    try {
        $top = Split-Path $out -Leaf
        foreach ($file in Get-ChildItem -LiteralPath $out -Recurse -File) {
            $name = "$top/" + $file.FullName.Substring($out.Length + 1).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $name,
                                                                         [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $archive.Dispose() }
    Write-Host "zip: $zipPath"
}
