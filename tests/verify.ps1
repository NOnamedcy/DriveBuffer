param([string]$Work='D:\CodexData\DriveBuffer',[switch]$CrossDisk)
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
$bin=Join-Path $Work 'app'
$exe=Join-Path $bin '盘缓.exe'
if (!(Test-Path $exe)) {throw '没有找到桌面工具'}
function Invoke-DesktopCheck([string]$Mode) {
    $p=Start-Process -FilePath $exe -WindowStyle Hidden -Wait -PassThru -ArgumentList $Mode
    if($p.ExitCode -ne 0){ throw "桌面检测失败 $Mode $($p.ExitCode)" }
}
Invoke-DesktopCheck '--verify'
if ($CrossDisk) {Invoke-DesktopCheck '--verify-sample'}
foreach ($pair in @('D D 32','D C 32','D G 129','D G 65537','D G 99999999999','D K 32','G D 32','X G 64')) {
    $params=$pair.Split(' ')
    & "$bin\DriveBench.exe" --run @params 2>$null
    if($LASTEXITCODE -ne 2){throw "未拒绝无效选择 $pair"}
}
Write-Output '通过桌面运行和输入保护验证'
exit 0
