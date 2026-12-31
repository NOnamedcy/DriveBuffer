# 只运行模拟测试和只读检查。未调用实验控制端或样本读写工具。
param([string]$Work='D:\CodexData\DriveBuffer')
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
$test=Join-Path $Work 'dotnet\bin\PreflightTests\release_win-x64\PreflightTests.exe'
if(!(Test-Path -LiteralPath $test)){throw '请先使用 build.ps1 -Target Tests 或 All 完成构建。'}
& $test $env:TEMP
if($LASTEXITCODE -ne 0){throw '只读检查回归未通过。'}
$lab=Join-Path $Work 'lab'
foreach($name in @('DriveBufferLab.sys','DriveBufferLab.cat')){
    $path=Join-Path $lab $name
    if(Test-Path -LiteralPath $path){
        $status=(Get-AuthenticodeSignature -LiteralPath $path).Status
        Write-Output "$name 签名状态 $status"
    }
}
