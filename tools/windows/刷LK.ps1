<#
  刷LK.ps1 - 把同一个 LK 镜像写入两个槽（lk_a + lk_b）。

  Windows 原生运行：不需要安装 Python，也不需要 WSL。
    * 优先 fastboot：检测到 fastboot 设备时直接双槽刷入；
    * 没有 fastboot 时走 BROM：使用包内 runtime\python.exe + mtkclient。

  用法：
    刷LK.bat                        使用脚本同目录的 lk.img
    刷LK.bat -Image D:\lk.img       指定镜像
    刷LK.bat -Brom                  强制走 BROM/preloader
    刷LK.bat -NoReboot              刷完不重启
    刷LK.bat -Expect BW03           BROM：序列号前缀不匹配就中止
    刷LK.bat -NoVerify              BROM：跳过回读校验
    刷LK.bat -Yes                   不再询问确认
#>
[CmdletBinding()]
param(
    [string]$Image = "",
    [switch]$Brom,
    [switch]$NoReboot,
    [switch]$NoVerify,
    [switch]$Yes,
    [string]$Expect = ""
)

$ErrorActionPreference = "Stop"

$Root   = Split-Path -Parent $MyInvocation.MyCommand.Path
$Py     = Join-Path $Root "runtime\python.exe"
$MtkPy  = Join-Path $Root "mtkclient\mtk.py"

function Write-Info([string]$msg) { Write-Host "[刷机] $msg" -ForegroundColor Cyan }
function Write-Warn2([string]$msg) { Write-Host "[警告] $msg" -ForegroundColor Yellow }
function Fail([string]$msg) {
    Write-Host "[错误] $msg" -ForegroundColor Red
    exit 1
}

function Resolve-LkImage {
    if (-not [string]::IsNullOrWhiteSpace($Image)) {
        if (-not (Test-Path -LiteralPath $Image)) { Fail "找不到镜像: $Image" }
        return (Resolve-Path -LiteralPath $Image).Path
    }
    $candidate = Join-Path $Root "lk.img"
    if (Test-Path -LiteralPath $candidate) { return $candidate }
    Fail "没有找到 LK 镜像。请把 lk.img 放在脚本同目录，或使用: 刷LK.bat -Image D:\path\lk.img"
}

function Find-Fastboot {
    $cmd = Get-Command fastboot -ErrorAction SilentlyContinue
    if ($null -ne $cmd) { return $cmd.Source }
    $local = Join-Path $Root "fastboot.exe"
    if (Test-Path -LiteralPath $local) { return $local }
    return $null
}

function Get-FastbootVar([string]$fb, [string]$name) {
    $out = & $fb getvar $name 2>&1 | Out-String
    $m = [regex]::Match($out, "(?im)^\s*(?:\(bootloader\)\s*)?$name\s*:\s*(\S+)")
    if ($m.Success) { return $m.Groups[1].Value }
    return ""
}

function Flash-ViaFastboot([string]$fb, [string]$img) {
    $devs = (& $fb devices 2>&1 | Out-String).Trim()
    if ([string]::IsNullOrWhiteSpace($devs)) { return $false }

    Write-Info "检测到 fastboot 设备: $devs"

    $product = Get-FastbootVar $fb "product"
    if ($product -ne "k85v1_64") {
        Fail "机型不对: '$product'（应为 k85v1_64），已中止。"
    }
    $panel = Get-FastbootVar $fb "panel"
    if ($panel -notmatch "^(st7703|st7123p)") {
        Fail "面板不对: '$panel'（应为 st7703* 或 st7123p*），已中止。"
    }
    Write-Info "机型: $product    面板: $panel"

    foreach ($p in @("lk_a", "lk_b")) {
        Write-Info "正在写入 $p ..."
        & $fb flash $p $img | Out-Host
        if ($LASTEXITCODE -ne 0) { Fail "写入 $p 失败。" }
    }

    if (-not $NoReboot) {
        Write-Info "正在重启 ..."
        & $fb reboot | Out-Host
    }
    Write-Info "完成：lk_a + lk_b 已写入。"
    return $true
}

function Get-SerialFromProinfo([string]$path) {
    $bytes = [IO.File]::ReadAllBytes($path)
    $sb = New-Object System.Text.StringBuilder
    foreach ($b in $bytes) {
        if ($b -ge 32 -and $b -lt 127) { [void]$sb.Append([char]$b) }
        else { [void]$sb.Append("`n") }
    }
    $text = $sb.ToString()
    $m = [regex]::Match($text, "BW[0-9A-Z]{8,32}")
    if (-not $m.Success) { $m = [regex]::Match($text, "[A-Z0-9]{8,32}") }
    if ($m.Success) { return $m.Value }
    return ""
}

function Flash-ViaBrom([string]$img) {
    if (-not (Test-Path -LiteralPath $Py)) {
        Fail "缺少 runtime\python.exe，请解压完整的压缩包。"
    }
    if (-not (Test-Path -LiteralPath $MtkPy)) {
        Fail "缺少 mtkclient\mtk.py，请解压完整的压缩包。"
    }

    Write-Host @"
------------------------------------------------------------------
本工具会把同一个镜像写入两个槽：lk_a 和 lk_b。
  * 不会清除用户数据
  * 写入过程中请不要拔线或断电
进入 BROM：先把设备完全关机，按住“音量上”（或“音量上+音量下”），
再插入 USB 线。
------------------------------------------------------------------
"@

    if (-not $Yes) {
        $answer = Read-Host "设备已关机并按住按键，继续吗？[y/N]"
        if ($answer -notmatch "^(y|yes)$") { Fail "已取消。" }
    }

    $tmp = Join-Path ([IO.Path]::GetTempPath()) ("armdeck-flash-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null

    if (-not [string]::IsNullOrWhiteSpace($Expect)) {
        $proinfo = Join-Path $tmp "proinfo.img"
        Write-Info "正在读取 proinfo（等待 preloader/BROM）..."
        & $Py $MtkPy r proinfo $proinfo | Out-Host
        if (($LASTEXITCODE -ne 0) -or (-not (Test-Path -LiteralPath $proinfo))) {
            Fail "读取 proinfo 失败，请重新进入 BROM 再试。"
        }
        $serial = Get-SerialFromProinfo $proinfo
        if ([string]::IsNullOrWhiteSpace($serial)) {
            Fail "无法从 proinfo 里解析序列号。"
        }
        Write-Info "设备序列号: $serial"
        if (-not $serial.StartsWith($Expect, [StringComparison]::OrdinalIgnoreCase)) {
            Fail "序列号不以 '$Expect' 开头，已中止（防止刷错设备）。"
        }
    }

    # 一次连接里同时写两个槽，避免中途断开
    Write-Info "正在写入 lk_a + lk_b ..."
    & $Py $MtkPy w "lk_a,lk_b" "$img,$img" --noreconnect | Out-Host
    if ($LASTEXITCODE -ne 0) { Fail "写入 lk_a / lk_b 失败。" }

    if (-not $NoVerify) {
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $img).Hash
        $backA = Join-Path $tmp "lk_a.img"
        $backB = Join-Path $tmp "lk_b.img"
        Write-Info "正在回读校验 lk_a + lk_b ..."
        & $Py $MtkPy r "lk_a,lk_b" "$backA,$backB" --noreconnect | Out-Host
        if (($LASTEXITCODE -eq 0) -and (Test-Path -LiteralPath $backA) -and (Test-Path -LiteralPath $backB)) {
            foreach ($pair in @(@("lk_a", $backA), @("lk_b", $backB))) {
                $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $pair[1]).Hash
                if ($hash -ne $got) { Fail "$($pair[0]) 回读校验不一致，请重新刷入！" }
                Write-Info "$($pair[0]) 校验通过"
            }
        } else {
            Write-Warn2 "无法回读（设备可能已退出 BROM）。"
            Write-Warn2 "写入命令本身已成功，本次跳过回读校验。"
        }
    }

    if (-not $NoReboot) {
        Write-Info "正在重启设备 ..."
        & $Py $MtkPy reset | Out-Host
    }

    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
    Write-Info "完成：lk_a + lk_b 已写入。"
}

# ---------------------------------------------------------------- 主流程
$img = Resolve-LkImage
Write-Info "镜像: $img"

if (-not $Brom) {
    $fb = Find-Fastboot
    if ($null -ne $fb) {
        if (Flash-ViaFastboot $fb $img) { exit 0 }
        Write-Info "没有检测到 fastboot 设备，改用 BROM。"
    } else {
        Write-Info "没有找到 fastboot.exe，改用 BROM。"
    }
}

Flash-ViaBrom $img
exit 0
