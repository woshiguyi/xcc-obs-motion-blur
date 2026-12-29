# 收集日志：环境报告、最近的 OBS 日志和崩溃报告，打包成桌面上的一个 zip。
#   -NoPause：不打开资源管理器、不等待按键（测试用）。
param([switch]$NoPause)
. (Join-Path $PSScriptRoot 'common.ps1')
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

Write-Host ''
Write-Host '====== 收集 相处 光流动态模糊 日志 ======' -ForegroundColor Cyan
Write-Host ''

$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$stage = Join-Path $env:TEMP "xcc-motion-blur-logs-$stamp"
# 用 New-Item 返回的完整长路径：%TEMP% 可能是短路径（C:\Users\ADMINI~1\...），
# 和 Get-ChildItem 给出的长路径长度不同，会把 zip 里的文件夹名截坏。
$stage = (New-Item -ItemType Directory -Force $stage).FullName

& (Join-Path $PSScriptRoot 'check.ps1') -Report (Join-Path $stage '环境检测.txt') | Out-Null
Write-Ok '环境检测报告'

function Copy-Some([string]$from, [string]$filter, [string]$toSub, [int]$newest = 0, [string]$label) {
    if (-not (Test-Path -LiteralPath $from)) { Write-Warn "$label：没有找到（$from）"; return }
    $files = Get-ChildItem -LiteralPath $from -Filter $filter -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending
    if ($newest) { $files = $files | Select-Object -First $newest }
    if (-not $files) { Write-Warn "$label：没有文件"; return }
    $dest = Join-Path $stage $toSub
    New-Item -ItemType Directory -Force $dest | Out-Null
    foreach ($f in $files) { Copy-Item -LiteralPath $f.FullName -Destination $dest -Force }
    Write-Ok "$label：$(@($files).Count) 个文件"
}

Copy-Some $ObsLogDir '*.txt' 'OBS日志' 3 'OBS 日志（最近 3 份）'
Copy-Some (Join-Path $env:APPDATA 'obs-studio\crashes') '*.txt' 'OBS崩溃' 2 'OBS 崩溃报告'

$desktop = [Environment]::GetFolderPath('Desktop')
$zip = Join-Path $desktop "运动模糊日志_$($env:COMPUTERNAME)_$stamp.zip"
$fs = [System.IO.File]::Open($zip, [System.IO.FileMode]::CreateNew)
$archive = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create, $false, [System.Text.Encoding]::UTF8)
try {
    Get-ChildItem -LiteralPath $stage -Recurse -File | ForEach-Object {
        $rel = $_.FullName.Substring($stage.Length).TrimStart('\').Replace('\', '/')
        $entry = $archive.CreateEntry($rel, [System.IO.Compression.CompressionLevel]::Optimal)
        $out = $entry.Open()
        # 日志文件可能正被 OBS 写着，用共享读打开
        $in = [System.IO.File]::Open($_.FullName, 'Open', 'Read', 'ReadWrite')
        try { $in.CopyTo($out) } finally { $in.Dispose(); $out.Dispose() }
    }
} finally { $archive.Dispose(); $fs.Dispose() }
Remove-Item -Recurse -Force -LiteralPath $stage

Write-Host ''
Write-Host "已保存到桌面：$zip" -ForegroundColor Green
Write-Info '把这个 zip 发给开发者即可。'
Write-Host ''
if (-not $NoPause) {
    Start-Process explorer.exe "/select,`"$zip`""
    Read-Host '按回车退出' | Out-Null
}
