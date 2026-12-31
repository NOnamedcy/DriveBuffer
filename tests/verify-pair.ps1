# 本脚本明确运行本机双盘样本。不会安装、启用或操作内核驱动。
param([string]$Work='D:\CodexData\DriveBuffer')
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
$bin=Join-Path $Work 'dotnet\bin\PreflightTests\release_win-x64'
$helper=Join-Path $Work 'check\DrivePair.exe'
if(!(Test-Path -LiteralPath $helper) -or !(Test-Path -LiteralPath "$bin\PreflightTests.exe")){throw '请先使用 build.ps1 -Target All 完成构建。'}
Copy-Item -LiteralPath $helper -Destination $bin -Force
function Get-SampleList {
    Get-ChildItem -LiteralPath 'D:\CodexData\DriveBuffer','F:\','G:\' -File -Force -Filter 'DriveBuffer-sample-*.tmp' | Sort-Object FullName | ForEach-Object FullName
}
$initial=@(Get-SampleList)
foreach($invalid in @('--run','--desktop','--start')){
    $null=& $helper $invalid D G 32768 2>$null
    if($LASTEXITCODE -ne 2){throw '样本工具意外接受了通用入口。'}
}
$psi=[Diagnostics.ProcessStartInfo]::new($helper,'--desktop-pair')
$psi.UseShellExecute=$false
$psi.CreateNoWindow=$true
$psi.RedirectStandardInput=$true
$psi.RedirectStandardOutput=$true
$psi.RedirectStandardError=$true
$p=[Diagnostics.Process]::Start($psi)
try{
    $p.StandardInput.WriteLine('cancel')
    $err=$p.StandardError.ReadToEndAsync()
    $stdout=$p.StandardOutput.ReadToEndAsync()
    $p.WaitForExit()
    if($p.ExitCode -ne 2 -or $err.Result.Trim() -ne 'cancel' -or $stdout.Result.Length){throw '取消结果不符合预期。'}
} finally {$p.Dispose()}
if((@(Get-SampleList) -join '|') -cne ($initial -join '|')){throw '取消后仍有待复核的临时文件。'}
Write-Output '取消验证与临时文件清理通过。'
& "$bin\PreflightTests.exe" $env:TEMP --pair
if($LASTEXITCODE -ne 0){throw '双盘验证未通过。'}
if((@(Get-SampleList) -join '|') -cne ($initial -join '|')){throw '完成后仍有待复核的临时文件。'}
Write-Output '桌面版复测两次通过，没有遗留样本。'
