# 由滤镜设置页的“收集日志”按钮启动（OBS 里，不显示窗口）。
# 把滤镜状态报告、系统和显卡信息、最近的 OBS 日志和崩溃报告打包成桌面上的一个 zip，
# 然后在资源管理器里选中它。
#   -ConfigDir <OBS 配置目录，里面有 logs、crashes>  -ObsDir <OBS 安装目录>  -StatusFile <滤镜写的状态报告>
param([string]$ConfigDir, [string]$ObsDir = '', [string]$StatusFile = '', [switch]$NoExplorer)
$ErrorActionPreference = 'Continue'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
# 用 New-Item 返回的完整长路径（%TEMP% 可能是短路径）
$stage = (New-Item -ItemType Directory -Force (Join-Path $env:TEMP "xcc-motion-blur-logs-$stamp")).FullName

# 1. 滤镜状态（滤镜自己写的：版本、每个滤镜的设置和实时数字）
if ($StatusFile -and (Test-Path -LiteralPath $StatusFile)) {
    Copy-Item -LiteralPath $StatusFile (Join-Path $stage '滤镜状态.txt')
    Remove-Item -LiteralPath $StatusFile -ErrorAction SilentlyContinue
}

# 2. 系统、显卡、OBS
$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("时间：$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')    电脑：$env:COMPUTERNAME")
try {
    $os = Get-CimInstance Win32_OperatingSystem
    $lines.Add("系统：$($os.Caption) $($os.Version) $($os.OSArchitecture)")
    $lines.Add("内存：$([math]::Round($os.TotalVisibleMemorySize / 1MB, 1)) GB")
    $lines.Add("CPU：$((Get-CimInstance Win32_Processor | Select-Object -First 1).Name)")
    foreach ($g in Get-CimInstance Win32_VideoController) { $lines.Add("显卡：$($g.Name)    驱动 $($g.DriverVersion)") }
} catch { $lines.Add("系统信息读取失败：$($_.Exception.Message)") }
$smi = Get-Command nvidia-smi -ErrorAction SilentlyContinue
if ($smi) {
    $q = & $smi.Source --query-gpu=name,driver_version,memory.total,memory.used,utilization.gpu,temperature.gpu --format=csv,noheader 2>$null
    foreach ($l in $q) { $lines.Add("nvidia-smi：$l") }
}
$hags = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers' -ErrorAction SilentlyContinue).HwSchMode
$lines.Add("硬件加速 GPU 计划：$(if ($hags -eq 2) { '开启' } else { '关闭' })")
if ($ObsDir) {
    $exe = Join-Path $ObsDir 'bin\64bit\obs64.exe'
    $ver = if (Test-Path -LiteralPath $exe) { (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion } else { '?' }
    $lines.Add("OBS：$ObsDir    版本 $ver")
    $dll = Join-Path $ObsDir 'obs-plugins\64bit\xcc-obs-motion-blur.dll'
    if (Test-Path -LiteralPath $dll) {
        $f = Get-Item -LiteralPath $dll
        $lines.Add("插件：$dll    $($f.Length) 字节    $($f.LastWriteTime)")
    }
}
$basic = Get-ChildItem -LiteralPath (Join-Path $ConfigDir 'basic\profiles') -Filter basic.ini -Recurse -ErrorAction SilentlyContinue
foreach ($b in $basic) {
    $t = Get-Content -LiteralPath $b.FullName -Raw
    $base = if ($t -match 'BaseCX=(\d+)[\s\S]*?BaseCY=(\d+)') { "$($Matches[1])x$($Matches[2])" } else { '?' }
    $fps = if ($t -match 'FPSCommon=(\S+)') { $Matches[1] } else { '?' }
    $lines.Add("配置文件「$($b.Directory.Name)」：画布 $base，帧率 $fps")
}
[IO.File]::WriteAllLines((Join-Path $stage '系统信息.txt'), $lines, (New-Object Text.UTF8Encoding($true)))

# 3. OBS 日志（最近 3 份，包括正在写的这一份）和崩溃报告
function Copy-Newest([string]$from, [string]$filter, [string]$toSub, [int]$count) {
    if (-not (Test-Path -LiteralPath $from)) { return }
    $files = Get-ChildItem -LiteralPath $from -Filter $filter -File -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First $count
    if (-not $files) { return }
    $dest = Join-Path $stage $toSub
    New-Item -ItemType Directory -Force $dest | Out-Null
    foreach ($f in $files) {
        # 正在写的日志用共享读打开
        $in = [IO.File]::Open($f.FullName, 'Open', 'Read', 'ReadWrite')
        $out = [IO.File]::Create((Join-Path $dest $f.Name))
        try { $in.CopyTo($out) } finally { $in.Dispose(); $out.Dispose() }
    }
}
Copy-Newest (Join-Path $ConfigDir 'logs') '*.txt' 'OBS日志' 3
Copy-Newest (Join-Path $ConfigDir 'crashes') '*.txt' 'OBS崩溃' 2

# 4. 打包到桌面
$desktop = [Environment]::GetFolderPath('Desktop')
$zip = Join-Path $desktop "运动模糊日志_$($env:COMPUTERNAME)_$stamp.zip"
$fs = [IO.File]::Open($zip, [IO.FileMode]::CreateNew)
$archive = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create, $false, [Text.Encoding]::UTF8)
try {
    Get-ChildItem -LiteralPath $stage -Recurse -File | ForEach-Object {
        $rel = $_.FullName.Substring($stage.Length).TrimStart('\').Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $rel,
                                                                     [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $archive.Dispose(); $fs.Dispose() }
Remove-Item -Recurse -Force -LiteralPath $stage

if (-not $NoExplorer) { Start-Process explorer.exe "/select,`"$zip`"" }
Write-Output $zip
