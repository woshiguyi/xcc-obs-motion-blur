# 公共函数：找 OBS、路径、输出格式。被其他脚本 dot-source。

$script:PluginName = 'xcc-obs-motion-blur'
$script:PackageRoot = Split-Path $PSScriptRoot -Parent
$script:PluginSource = Join-Path $script:PackageRoot '复制到OBS文件夹'
$script:PluginDll = 'obs-plugins\64bit\xcc-obs-motion-blur.dll'
$script:PluginEffect = 'data\obs-plugins\xcc-obs-motion-blur\flow-blur.effect'
$script:ObsLogDir = Join-Path $env:APPDATA 'obs-studio\logs'

function Write-Ok([string]$text) { Write-Host "  [正常] $text" -ForegroundColor Green }
function Write-Warn([string]$text) { Write-Host "  [注意] $text" -ForegroundColor Yellow }
function Write-Bad([string]$text) { Write-Host "  [失败] $text" -ForegroundColor Red }
function Write-Info([string]$text) { Write-Host "  $text" }

function Test-ObsDir([string]$dir) {
    return $dir -and (Test-Path -LiteralPath (Join-Path $dir 'bin\64bit\obs64.exe'))
}

# 依次找：注册表（官方安装版）、卸载信息、默认目录、Steam 各个库。
function Find-ObsDirs {
    $found = New-Object System.Collections.Generic.List[string]
    # 注册表里的路径可能带引号、参数或非法字符：先清理，非法的直接跳过，不报错。
    $add = { param($d)
        if (-not $d) { return }
        $d = "$d".Trim().Trim('"').TrimEnd('\')
        if ($d.IndexOfAny([IO.Path]::GetInvalidPathChars()) -ge 0) { return }
        try { if ((Test-ObsDir $d) -and -not $found.Contains($d)) { $found.Add($d) } } catch {}
    }
    foreach ($key in 'HKLM:\SOFTWARE\OBS Studio', 'HKLM:\SOFTWARE\WOW6432Node\OBS Studio', 'HKCU:\SOFTWARE\OBS Studio') {
        if (Test-Path -LiteralPath $key) { & $add (Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue).'(default)' }
    }
    foreach ($root in 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall',
                      'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall',
                      'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall') {
        Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue | ForEach-Object {
            $p = Get-ItemProperty -LiteralPath $_.PSPath -ErrorAction SilentlyContinue
            if ($p.DisplayName -like 'OBS Studio*') {
                & $add $p.InstallLocation
                # UninstallString 可能是 "C:\...\uninstall.exe" /参数：只取 exe 的路径
                if ($p.UninstallString -match '^\s*"([^"]+)"' -or $p.UninstallString -match '^\s*(\S+\.exe)') {
                    & $add ([IO.Path]::GetDirectoryName($Matches[1]))
                }
            }
        }
    }
    & $add (Join-Path $env:ProgramFiles 'obs-studio')
    # Steam：主目录 + libraryfolders.vdf 里的每个库
    $steamRoots = @()
    foreach ($key in 'HKCU:\SOFTWARE\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam') {
        if (-not (Test-Path -LiteralPath $key)) { continue }
        $p = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
        if ($p.SteamPath) { $steamRoots += $p.SteamPath.Replace('/', '\') }
        if ($p.InstallPath) { $steamRoots += $p.InstallPath }
    }
    $libraries = @()
    foreach ($s in $steamRoots | Select-Object -Unique) {
        $libraries += $s
        $vdf = Join-Path $s 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            foreach ($m in [regex]::Matches((Get-Content -LiteralPath $vdf -Raw), '"path"\s+"([^"]+)"')) {
                $libraries += $m.Groups[1].Value.Replace('\\', '\')
            }
        }
    }
    foreach ($lib in $libraries | Select-Object -Unique) { & $add (Join-Path $lib 'steamapps\common\OBS Studio') }
    return $found
}

function Select-ObsDirDialog {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = '请选择 OBS 的安装文件夹（里面有 bin、data、obs-plugins 三个文件夹）'
    if ($dialog.ShowDialog() -eq 'OK' -and (Test-ObsDir $dialog.SelectedPath)) { return $dialog.SelectedPath }
    return $null
}

function Wait-ObsClosed {
    while (Get-Process obs64 -ErrorAction SilentlyContinue) {
        Write-Warn 'OBS 正在运行，请先完全关闭 OBS（包括托盘图标），然后按回车继续。'
        [void](Read-Host)
    }
}

function Test-SameFile([string]$a, [string]$b) {
    return (Test-Path -LiteralPath $a) -and (Test-Path -LiteralPath $b) -and
           ((Get-FileHash -LiteralPath $a).Hash -eq (Get-FileHash -LiteralPath $b).Hash)
}

# 插件的两个关键文件都和安装包一致
function Test-PluginInstalled([string]$obs) {
    return (Test-SameFile (Join-Path $PluginSource $PluginDll) (Join-Path $obs $PluginDll)) -and
           (Test-SameFile (Join-Path $PluginSource $PluginEffect) (Join-Path $obs $PluginEffect))
}
