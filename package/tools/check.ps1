# 环境检测：系统、显卡、OBS、插件。
#   -Report <文件>：把结果同时写进文件（收集日志时用），并且不在结尾暂停。
param([string]$Report = '')
. (Join-Path $PSScriptRoot 'common.ps1')

if ($Report) { Start-Transcript -LiteralPath $Report -Force | Out-Null }
$problems = 0

Write-Host ''
Write-Host '====== 相处 光流动态模糊 环境检测 ======' -ForegroundColor Cyan
Write-Host "  时间：$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')    电脑：$env:COMPUTERNAME"
Write-Host ''

# 系统
Write-Host '[系统]'
$os = Get-CimInstance Win32_OperatingSystem
Write-Info "$($os.Caption) $($os.Version) $($os.OSArchitecture)"
if ($os.OSArchitecture -notmatch '64') { Write-Bad '需要 64 位 Windows。'; $problems++ }
if ([int]($os.Version.Split('.')[0]) -lt 10) { Write-Bad '需要 Windows 10 或 11。'; $problems++ }
if (Test-Path -LiteralPath "$env:windir\System32\D3DCompiler_47.dll") { Write-Ok 'D3DCompiler_47 存在（编译滤镜的着色器要用）' }
else { Write-Bad '缺少 D3DCompiler_47.dll，请运行 Windows 更新。'; $problems++ }
$cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name
$ram = [math]::Round($os.TotalVisibleMemorySize / 1MB, 1)
Write-Info "CPU：$cpu    内存：$ram GB"

# 显卡
Write-Host ''
Write-Host '[显卡]'
$gpus = Get-CimInstance Win32_VideoController | Where-Object { $_.Name -notmatch 'Virtual|Remote|Parsec|ToDesk|Oray|AskLink|GameViewer|Basic Display|IddDriver' }
foreach ($g in $gpus) { Write-Info "$($g.Name)    驱动 $($g.DriverVersion)" }
$nv = $gpus | Where-Object { $_.Name -match 'NVIDIA' } | Select-Object -First 1
# 注意：PowerShell 把中文引号“”也当成双引号，所以双引号字符串里只用「」。
if ($nv) { Write-Ok "$($nv.Name)（N 卡，推荐分析精度选「高」或「中」）" }
elseif ($gpus | Where-Object { $_.Name -match 'AMD|Radeon' }) { Write-Ok 'AMD 显卡也能用（滤镜只用通用 DirectX 11）' }
else { Write-Warn '只有核显：能运行，但 1080p60 可能吃力，建议分析精度选“低”、采样数调到 12 左右。' }

# OBS
Write-Host ''
Write-Host '[OBS]'
$dirs = @(Find-ObsDirs)
if (-not $dirs.Count) { Write-Bad '没有找到 OBS（如果装在别的位置，安装时手动选择即可）。'; $problems++ }
foreach ($d in $dirs) {
    $ver = (Get-Item -LiteralPath (Join-Path $d 'bin\64bit\obs64.exe')).VersionInfo.ProductVersion
    Write-Info "$d    版本 $ver"
    if ($ver -and [int]($ver.Split('.')[0]) -lt 28) { Write-Bad '  OBS 版本低于 28，不支持。'; $problems++ }
    if (Test-Path -LiteralPath (Join-Path $d $PluginDll)) {
        $pv = if (Test-PluginInstalled $d) { '和本安装包一致' } else { '和本安装包不一致（旧版本？请重新运行一键安装）' }
        Write-Ok "  插件已安装（$pv）"
    } else { Write-Warn '  插件没有装在这个 OBS 里。' }
}
$basic = Get-ChildItem -LiteralPath (Join-Path $env:APPDATA 'obs-studio\basic\profiles') -Filter basic.ini -Recurse -ErrorAction SilentlyContinue
foreach ($b in $basic) {
    $t = Get-Content -LiteralPath $b.FullName -Raw
    $base = if ($t -match 'BaseCX=(\d+)[\s\S]*?BaseCY=(\d+)') { "$($Matches[1])x$($Matches[2])" } else { '?' }
    $fps = if ($t -match 'FPSCommon=(\S+)') { $Matches[1] } else { '?' }
    Write-Info "配置文件「$($b.Directory.Name)」：画布 $base，帧率 $fps"
}

# 最近一次 OBS 日志里插件的情况
Write-Host ''
Write-Host '[最近一次 OBS 日志]'
$last = Get-ChildItem -LiteralPath $ObsLogDir -Filter '*.txt' -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $last) { Write-Info '没有 OBS 日志。' }
else {
    Write-Info $last.FullName
    $lines = Get-Content -LiteralPath $last.FullName -Encoding UTF8 | Where-Object { $_ -match 'flow-motion-blur|flow-blur' }
    if (-not $lines) { Write-Warn '日志里没有本插件的记录（插件没装，或者 OBS 没有加载它）。' }
    foreach ($l in $lines) {
        if ($l -match 'ERROR|error|could not|not found|failed') { Write-Bad $l.Trim(); $problems++ } else { Write-Info $l.Trim() }
    }
}

Write-Host ''
if ($problems) { Write-Host "发现 $problems 个问题，请按上面的提示处理。" -ForegroundColor Red }
else { Write-Host '环境检查通过。' -ForegroundColor Green }
Write-Host ''

if ($Report) { Stop-Transcript | Out-Null } else { Read-Host '按回车退出' }
