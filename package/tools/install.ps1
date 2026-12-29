# 一键安装 相处 光流动态模糊 OBS 滤镜。
#   不带参数：找到 OBS，复制插件；写入 Program Files 时自动申请管理员权限。
#   -CopyPluginTo <OBS目录>：只复制插件文件（管理员权限的那一半，由本脚本自己调用）。
#   -ObsDir <目录> -NoPause：指定 OBS 目录、不等待按键（测试用）。
param([string]$CopyPluginTo = '', [string]$ResultFile = '', [string]$ObsDir = '', [switch]$NoPause)
. (Join-Path $PSScriptRoot 'common.ps1')
function Exit-Script([int]$code) { if (-not $NoPause) { Read-Host '按回车退出' | Out-Null }; exit $code }

if ($CopyPluginTo) {
    try {
        Copy-Item -Recurse -Force (Join-Path $PluginSource 'obs-plugins\*') (Join-Path $CopyPluginTo 'obs-plugins')
        Copy-Item -Recurse -Force (Join-Path $PluginSource 'data\*') (Join-Path $CopyPluginTo 'data')
        if ($ResultFile) { 'OK' | Set-Content -Encoding UTF8 $ResultFile }
    } catch {
        if ($ResultFile) { "FAIL: $($_.Exception.Message)" | Set-Content -Encoding UTF8 $ResultFile }
    }
    return
}

Write-Host ''
Write-Host '====== 相处 光流动态模糊 一键安装 ======' -ForegroundColor Cyan
Write-Host ''

if (-not (Test-Path -LiteralPath $PluginSource)) {
    Write-Bad '找不到“复制到OBS文件夹”。请先把压缩包完整解压，再运行本脚本。'
    Exit-Script 1
}

if (-not $NoPause) { Wait-ObsClosed }

# 1. 找 OBS
$dirs = @(if ($ObsDir) { $ObsDir } else { Find-ObsDirs })
$obs = $null
if ($dirs.Count -eq 1) {
    $obs = $dirs[0]
} elseif ($dirs.Count -gt 1) {
    Write-Info '找到多个 OBS：'
    for ($i = 0; $i -lt $dirs.Count; $i++) { Write-Info "  [$($i + 1)] $($dirs[$i])" }
    $index = 0
    while ($true) {
        $pick = Read-Host '  输入序号选择要安装到哪个（直接回车选第 1 个）'
        if (-not $pick) { $index = 1; break }
        if ([int]::TryParse($pick.Trim(), [ref]$index) -and $index -ge 1 -and $index -le $dirs.Count) { break }
        Write-Warn "请输入 1 到 $($dirs.Count) 之间的数字。"
    }
    $obs = $dirs[$index - 1]
} else {
    Write-Warn '没有自动找到 OBS，请在弹出的窗口里选择 OBS 的安装文件夹。'
    $obs = Select-ObsDirDialog
}
if (-not (Test-ObsDir $obs)) { Write-Bad '没有选到有效的 OBS 文件夹（应包含 bin\64bit\obs64.exe）。'; Exit-Script 1 }
$obsVersion = (Get-Item -LiteralPath (Join-Path $obs 'bin\64bit\obs64.exe')).VersionInfo.ProductVersion
Write-Ok "OBS：$obs（版本 $obsVersion）"
if ($obsVersion -and [int]($obsVersion.Split('.')[0]) -lt 28) { Write-Bad 'OBS 版本低于 28，插件不支持，请先升级 OBS。'; Exit-Script 1 }

# 2. 插件 → OBS 目录（Program Files 需要管理员；Steam 版通常不需要）
$copied = $false
try {
    & (Join-Path $PSScriptRoot 'install.ps1') -CopyPluginTo $obs
    $copied = Test-PluginInstalled $obs
} catch {}
if (-not $copied) {
    Write-Info '写入 OBS 文件夹需要管理员权限，马上会弹出确认窗口，请点“是”。'
    $result = Join-Path $env:TEMP 'xcc-motion-blur-install-result.txt'
    Remove-Item -LiteralPath $result -ErrorAction SilentlyContinue
    try {
        Start-Process powershell -Verb RunAs -Wait -WindowStyle Hidden -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $PSScriptRoot 'install.ps1')`"",
            '-CopyPluginTo', "`"$obs`"", '-ResultFile', "`"$result`"")
    } catch {
        Write-Bad '没有获得管理员权限，插件没有装上。'
        Exit-Script 1
    }
    $copied = Test-PluginInstalled $obs
}
if (-not $copied) { Write-Bad '插件文件复制后校验不一致，安装失败。'; Exit-Script 1 }
Write-Ok "插件：$(Join-Path $obs $PluginDll)"

Write-Host ''
Write-Host '安装完成。' -ForegroundColor Green
Write-Info '使用方法：打开 OBS → 在游戏采集源上右键 → 滤镜 → 效果滤镜点“+” → “相处 光流动态模糊”。'
Write-Info '出问题时运行“收集日志.bat”，把桌面上生成的 zip 发给开发者。'
Write-Host ''
Exit-Script 0
