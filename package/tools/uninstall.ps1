# 卸载：删除 OBS 里的插件文件。
#   -ObsDir <目录> -NoPause：只处理指定 OBS、不暂停（测试用）。
param([string]$RemoveFrom = '', [string]$ResultFile = '', [string]$ObsDir = '', [switch]$NoPause)
. (Join-Path $PSScriptRoot 'common.ps1')

function Remove-PluginFiles([string]$obs) {
    Remove-Item -LiteralPath (Join-Path $obs $PluginDll) -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $obs 'obs-plugins\64bit\xcc-obs-motion-blur.pdb') -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $obs 'data\obs-plugins\xcc-obs-motion-blur') -Recurse -Force -ErrorAction SilentlyContinue
    # legacy pre-rebrand files (same filter id; remove to avoid duplicate registration)
    Remove-Item -LiteralPath (Join-Path $obs 'obs-plugins\64bit\obs-flow-motion-blur.dll') -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $obs 'data\obs-plugins\obs-flow-motion-blur') -Recurse -Force -ErrorAction SilentlyContinue
    return -not (Test-Path -LiteralPath (Join-Path $obs $PluginDll))
}

if ($RemoveFrom) {
    $ok = Remove-PluginFiles $RemoveFrom
    if ($ResultFile) { $(if ($ok) { 'OK' } else { 'FAIL' }) | Set-Content -Encoding UTF8 $ResultFile }
    return
}

Write-Host ''
Write-Host '====== 卸载 相处 光流动态模糊 ======' -ForegroundColor Cyan
Write-Host ''
if (-not $NoPause) { Wait-ObsClosed }

$any = $false
foreach ($obs in @(if ($ObsDir) { $ObsDir } else { Find-ObsDirs })) {
    if (-not (Test-Path -LiteralPath (Join-Path $obs $PluginDll))) { continue }
    $any = $true
    if (Remove-PluginFiles $obs) { Write-Ok "已从 $obs 删除插件"; continue }
    Write-Info '删除需要管理员权限，马上会弹出确认窗口，请点“是”。'
    $result = Join-Path $env:TEMP 'xcc-motion-blur-uninstall-result.txt'
    Remove-Item -LiteralPath $result -ErrorAction SilentlyContinue
    try {
        Start-Process powershell -Verb RunAs -Wait -WindowStyle Hidden -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $PSScriptRoot 'uninstall.ps1')`"",
            '-RemoveFrom', "`"$obs`"", '-ResultFile', "`"$result`"")
    } catch {}
    if (-not (Test-Path -LiteralPath (Join-Path $obs $PluginDll))) { Write-Ok "已从 $obs 删除插件" }
    else { Write-Bad "没能从 $obs 删除插件" }
}
if (-not $any) { Write-Info '没有在任何 OBS 里找到这个插件。' }

Write-Host ''
Write-Host '卸载完成。场景里已经添加的“相处 光流动态模糊”滤镜会显示为无效滤镜，可以在 OBS 里手动删除。' -ForegroundColor Green
Write-Host ''
if (-not $NoPause) { Read-Host '按回车退出' | Out-Null }
