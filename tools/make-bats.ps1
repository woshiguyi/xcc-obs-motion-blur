# 从 package\tools\*.ps1 生成发布包里的三个单文件 bat：环境检测.bat、卸载.bat、收集日志.bat。
# 每个 bat 自己带着 PowerShell 脚本（文件后半段），不需要 tools 文件夹。
#   powershell -File tools\make-bats.ps1 -Out <文件夹>
# 测试用环境变量：XCC_OBSDIR（卸载只处理这个 OBS）、XCC_NOPAUSE=1（不暂停、不询问、不打开资源管理器）
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
$tools = Join-Path $PSScriptRoot '..\package\tools'

function Read-Src([string]$name) { [IO.File]::ReadAllText((Join-Path $tools $name), [Text.Encoding]::UTF8).Replace("`r`n", "`n") }
function Cut([string]$text, [string]$old, [string]$new) {
    $old = $old.Replace("`r`n", "`n"); $new = $new.Replace("`r`n", "`n")
    if (-not $text.Contains($old)) { throw "make-bats: 在脚本里找不到要替换的内容：$old" }
    return $text.Replace($old, $new)
}

# 公共函数：去掉“安装包旁边的文件夹”那两行（发布包里已经没有这个文件夹了）
$common = Read-Src 'common.ps1'
$common = Cut $common "`$script:PackageRoot = Split-Path `$PSScriptRoot -Parent`n" ''
$common = Cut $common "`$script:PluginSource = Join-Path `$script:PackageRoot '复制到OBS文件夹'`n" ''

# 环境检测：不再和安装包里的文件比对版本
$check = Read-Src 'check.ps1'
$check = Cut $check "param([string]`$Report = '')`n" ''
$check = Cut $check ". (Join-Path `$PSScriptRoot 'common.ps1')`n" ''
$check = Cut $check @'
        $pv = if (Test-PluginInstalled $d) { '和本安装包一致' } else { '和本安装包不一致（旧版本？请重新运行一键安装）' }
        Write-Ok "  插件已安装（$pv）"
'@ '        Write-Ok "  插件已安装"
'
$check = $check.Replace('一键安装', '相处OBS实时动态模糊-Setup.exe 安装')

# 收集日志：环境报告改成调用同一个 bat 里的函数
$collect = Read-Src 'collect-logs.ps1'
$collect = Cut $collect "param([switch]`$NoPause)`n" "`$NoPause = [bool]`$env:XCC_NOPAUSE`n"
$collect = Cut $collect ". (Join-Path `$PSScriptRoot 'common.ps1')`n" ''
$collect = Cut $collect "& (Join-Path `$PSScriptRoot 'check.ps1') -Report (Join-Path `$stage '环境检测.txt') | Out-Null" "Invoke-Check (Join-Path `$stage '环境检测.txt') | Out-Null"
$collect = "function Invoke-Check([string]`$Report) {`n$check`n}`n`n" + $collect

# 卸载：提权删除改成直接把删除命令交给管理员 PowerShell（不再调用 uninstall.ps1 文件）
$uninstall = Read-Src 'uninstall.ps1'
$uninstall = Cut $uninstall "param([string]`$RemoveFrom = '', [string]`$ResultFile = '', [string]`$ObsDir = '', [switch]`$NoPause)`n" "`$RemoveFrom = ''; `$ResultFile = ''; `$ObsDir = `$env:XCC_OBSDIR; `$NoPause = [bool]`$env:XCC_NOPAUSE`n"
$uninstall = Cut $uninstall ". (Join-Path `$PSScriptRoot 'common.ps1')`n" ''
$uninstall = Cut $uninstall @'
        Start-Process powershell -Verb RunAs -Wait -WindowStyle Hidden -ArgumentList @(
            '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $PSScriptRoot 'uninstall.ps1')`"",
            '-RemoveFrom', "`"$obs`"", '-ResultFile', "`"$result`"")
'@ @'
        $q = $obs.Replace("'", "''")
        $elev = "Remove-Item -LiteralPath '$q\obs-plugins\64bit\xcc-obs-motion-blur.dll' -Force -ErrorAction SilentlyContinue; " +
                "Remove-Item -LiteralPath '$q\obs-plugins\64bit\xcc-obs-motion-blur.pdb' -Force -ErrorAction SilentlyContinue; " +
                "Remove-Item -LiteralPath '$q\data\obs-plugins\xcc-obs-motion-blur' -Recurse -Force -ErrorAction SilentlyContinue; " +
                "Remove-Item -LiteralPath '$q\obs-plugins\64bit\obs-flow-motion-blur.dll' -Force -ErrorAction SilentlyContinue; " +
                "Remove-Item -LiteralPath '$q\data\obs-plugins\obs-flow-motion-blur' -Recurse -Force -ErrorAction SilentlyContinue"
        Start-Process powershell -Verb RunAs -Wait -WindowStyle Hidden -ArgumentList @(
            '-NoProfile', '-EncodedCommand', [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($elev)))
'@

# bat 头：cmd 只执行前几行（都是英文），把整个文件交给 PowerShell，从 #__PS__BEGIN 那行开始当脚本运行
$header = @'
@echo off
set "XCC_SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$s=[IO.File]::ReadAllText($env:XCC_SELF,[Text.Encoding]::UTF8); $i=$s.IndexOf('#__PS__'+'BEGIN'); & ([ScriptBlock]::Create($s.Substring($i)))"
exit /b
#__PS__BEGIN
'@.Replace("`r`n", "`n")

New-Item -ItemType Directory -Force $Out | Out-Null
$utf8 = New-Object Text.UTF8Encoding $false # cmd 读不了带 BOM 的 bat
foreach ($bat in @(@('环境检测.bat', $check), @('收集日志.bat', $collect), @('卸载.bat', $uninstall))) {
    $text = ($header + $common + "`n" + $bat[1]).Replace("`n", "`r`n")
    [IO.File]::WriteAllText((Join-Path $Out $bat[0]), $text, $utf8)
}
Write-Host "bats: $Out"
