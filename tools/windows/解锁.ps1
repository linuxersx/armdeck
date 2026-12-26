<#
  解锁.ps1 - 解锁 MTK bootloader（seccfg），不清除用户数据。

  使用包内自带的 runtime\python.exe 运行（无需安装 Python）。
  已在 MT6785 掌机（Konkr Pocket Advance BW03 / AYANEO Pocket Air Mini）验证。

  用法：
    解锁.bat                        交互式
    解锁.bat -Yes                   不再询问
    解锁.bat -Expect BW03           序列号前缀不匹配就中止
    解锁.bat -FlashLk C:\lk.img     解锁后顺便刷入两个槽（lk_a + lk_b）并校验
#>
[CmdletBinding()]
param(
    [switch]$Yes,
    [string]$Expect = "",
    [string]$BackupDir = "",
    [string]$FlashLk = ""
)

$ErrorActionPreference = "Stop"

$Root    = Split-Path -Parent $MyInvocation.MyCommand.Path
$Py      = Join-Path $Root "runtime\python.exe"
$MtkDir  = Join-Path $Root "mtkclient"
$MtkPy   = Join-Path $MtkDir "mtk.py"
$LogDir  = Join-Path $Root "logs"

function Write-Info([string]$msg) { Write-Host "[解锁] $msg" -ForegroundColor Cyan }
function Write-Warn2([string]$msg) { Write-Host "[警告] $msg" -ForegroundColor Yellow }
function Fail([string]$msg) {
    Write-Host "[错误] $msg" -ForegroundColor Red
    exit 1
}

if (-not (Test-Path -LiteralPath $Py))    { Fail "缺少 runtime\python.exe，请解压完整的压缩包。" }
if (-not (Test-Path -LiteralPath $MtkPy)) { Fail "缺少 mtkclient\mtk.py，请解压完整的压缩包。" }
if ([string]::IsNullOrWhiteSpace($BackupDir)) { $BackupDir = Join-Path $Root "unlock-backup" }

New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$Tmp = Join-Path ([IO.Path]::GetTempPath()) ("mtk-unlock-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $Tmp | Out-Null

Write-Host @"
------------------------------------------------------------------
本工具会改写 seccfg 的 bootloader 锁标志（locked -> unlocked）。
  * 不会清除用户数据（不走 fastboot 的解锁流程）
  * 不会修改 secure boot / 签名策略
  * 写入过程中请不要拔线或断电
已解锁的设备重复运行是安全的。
------------------------------------------------------------------
"@

# ---------------------------------------------------------------- 设备
$proinfo = Join-Path $Tmp "proinfo.img"
$proinfoLog = Join-Path $LogDir "proinfo.log"
Write-Info "等待设备进入 preloader/BROM 并读取 proinfo ..."
& $Py $MtkPy r proinfo $proinfo 2>&1 | Tee-Object -FilePath $proinfoLog | Out-Host
if (($LASTEXITCODE -ne 0) -or (-not (Test-Path -LiteralPath $proinfo))) {
    Fail "连接失败。请把设备完全关机，按住音量上（或上+下），插 USB 后重试。"
}

# 从 proinfo 里提取序列号
$sb = New-Object System.Text.StringBuilder
foreach ($b in [IO.File]::ReadAllBytes($proinfo)) {
    if ($b -ge 32 -and $b -lt 127) { [void]$sb.Append([char]$b) } else { [void]$sb.Append("`n") }
}
$text = $sb.ToString()
$m = [regex]::Match($text, "BW[0-9A-Z]{8,32}")
if (-not $m.Success) { $m = [regex]::Match($text, "[A-Z0-9]{8,32}") }
$serial = if ($m.Success) { $m.Value } else { "unknown" }

Write-Info "设备序列号: $serial"

if (-not [string]::IsNullOrWhiteSpace($Expect)) {
    if (-not $serial.StartsWith($Expect, [StringComparison]::OrdinalIgnoreCase)) {
        Fail "序列号不以 '$Expect' 开头，已中止（防止刷错设备）。"
    }
}

if (-not $Yes) {
    $answer = Read-Host "继续解锁 seccfg 吗？[y/N]"
    if ($answer -notmatch "^(y|yes)$") { Fail "已取消。" }
}

# ---------------------------------------------------------------- 备份
$stamp  = Get-Date -Format "yyyyMMdd-HHmmss"
$outDir = Join-Path $BackupDir ("$serial-$stamp")
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$seccfg = Join-Path $outDir "seccfg.img"

Write-Info "正在备份 seccfg（8 MB）..."
$backupLog = Join-Path $LogDir "backup.log"
& $Py $MtkPy r seccfg $seccfg 2>&1 | Tee-Object -FilePath $backupLog | Out-Host
if (($LASTEXITCODE -ne 0) -or (-not (Test-Path -LiteralPath $seccfg)) -or ((Get-Item $seccfg).Length -lt 1MB)) {
    Fail "seccfg 备份失败或不完整，未做任何修改。请重新进入 preloader 再试。"
}
Copy-Item -Force $proinfo (Join-Path $outDir "proinfo.img")
Write-Info "备份完成: $outDir"

# ---------------------------------------------------------------- 解锁
# mtkclient 即使 DA 报错也可能返回 0，所以还要看输出。
Write-Info "正在写入 seccfg unlock ..."
$unlockLog = Join-Path $LogDir "unlock.log"
$unlockOut = & $Py $MtkPy da seccfg unlock 2>&1 | Tee-Object -FilePath $unlockLog | Out-String
if ($unlockOut -match "(?i)already unlocked") {
    Write-Warn2 "设备已经是 unlocked，无需修改。"
} elseif ($unlockOut -match "(?i)successfully wrote seccfg|unlock.*success") {
    Write-Info "seccfg 已写入 unlocked。"
} else {
    Fail "解锁失败。备份在 $outDir；可重试或回刷: mtk.py w seccfg `"$seccfg`""
}

# ---------------------------------------------------------------- 可选：刷 LK（双槽）
if (-not [string]::IsNullOrWhiteSpace($FlashLk)) {
    if (-not (Test-Path -LiteralPath $FlashLk)) { Fail "找不到 LK 镜像: $FlashLk" }
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $FlashLk).Hash

    # 一次连接里同时写两个槽
    Write-Info "正在刷入 lk_a + lk_b ..."
    & $Py $MtkPy w "lk_a,lk_b" "$FlashLk,$FlashLk" | Out-Host
    if ($LASTEXITCODE -ne 0) { Fail "写入 lk_a / lk_b 失败。" }

    $backA = Join-Path $Tmp "lk_a-verify.img"
    $backB = Join-Path $Tmp "lk_b-verify.img"
    Write-Info "正在回读校验 lk_a + lk_b ..."
    & $Py $MtkPy r "lk_a,lk_b" "$backA,$backB" | Out-Host
    if (($LASTEXITCODE -ne 0) -or (-not (Test-Path -LiteralPath $backA)) -or (-not (Test-Path -LiteralPath $backB))) {
        Fail "回读 lk_a / lk_b 失败。"
    }
    foreach ($pair in @(@("lk_a", $backA), @("lk_b", $backB))) {
        $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $pair[1]).Hash
        if ($hash -ne $got) { Fail "$($pair[0]) 回读校验不一致，请重新刷入！" }
        Write-Info "$($pair[0]) 校验通过"
    }
    Write-Info "两个槽都已刷入并校验。"
}

Remove-Item -Recurse -Force $Tmp -ErrorAction SilentlyContinue

Write-Host ""
Write-Host "完成。" -ForegroundColor Green
Write-Host "  * 重新上电后可在 fastboot 里验证:  fastboot getvar unlocked   （应为 yes）"
Write-Host "  * 之后 fastboot flash ... 可以直接写分区，不需要再进 BROM。"
Write-Host "  * 备份目录: $outDir"
Write-Host "  * 恢复命令:  runtime\python.exe mtkclient\mtk.py w seccfg `"$seccfg`""
Write-Host ""
