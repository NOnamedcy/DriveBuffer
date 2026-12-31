# 所有案例只用临时副本。禁止调用实际预存、停用、驱动控制和 DISM 操作。
param([string]$Work='D:\CodexData\DriveBuffer',[Parameter(Mandatory)][string]$Stage)
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
$Stage=[IO.Path]::GetFullPath($Stage)
if((Split-Path $Stage -Parent) -ne $Work -or (Split-Path $Stage -Leaf) -notmatch '^signed08-Candidate-[a-f0-9]{32}$'){
    throw '需要独立的签名验证目录'
}
$root=Join-Path $env:TEMP ('Recovery08-'+[guid]::NewGuid().ToString('N'))
$source="$Stage-runtime"
$exe=Join-Path $Work 'bin\DriveRecovery.exe'
$verifier=Join-Path $Work 'boot\DriveBufferBoot.exe'
$hash=(Get-FileHash -LiteralPath "$Stage\Candidate.inf").Hash
$expected=(Get-Content -LiteralPath "$Stage\签名核验.json" -Raw|ConvertFrom-Json).InfSha256
if($hash -ne $expected -or (Test-Path -LiteralPath $root)){throw '回退卡或临时目录异常'}
New-Item -ItemType Directory -Path "$root\INF","$root\driver" | Out-Null
function Test-DriverCopy([string]$Case,[string]$Digest,[int]$Code){
    $result=(& $exe --scan-copy $root $Digest 2>&1|Out-String).Trim()
    if($LASTEXITCODE -ne $Code -or ($Code -eq 0 -and $result -cne 'oem157.inf')){throw "$Case 结果异常 $result"}
    Write-Output "离线模板回放通过  $Case"
}
function Test-ReceiptRejection([string]$Case,[string]$Reason){
    $result=(& $verifier --verify $root 2>&1|Out-String).Trim()
    if($LASTEXITCODE -ne 2 -or !$result.Contains($Reason)){throw "$Case 结果异常 $result"}
    Write-Output "清单拒绝测试通过  $Case"
}
Copy-Item -LiteralPath "$Stage\Candidate.inf" -Destination $root
Test-DriverCopy '未发布时拒绝猜测' $hash 2
Copy-Item -LiteralPath "$Stage\Candidate.inf" -Destination "$root\INF\oembak.inf"
Test-DriverCopy '忽略非数字发布名' $hash 2
Copy-Item -LiteralPath "$Stage\Candidate.inf" -Destination "$root\INF\oem157.inf"
Test-DriverCopy '唯一发布名逐字节核对' $hash 0
# 相同型号、版本和大小，仅驱动签名摘要不同，不得当作同一次构建。
$copy=Get-Content -LiteralPath "$root\INF\oem157.inf" -Raw
$other=$copy -creplace '(?<=盘缓驱动 SHA256 )[A-F0-9]{64}',('C'*64)
if($other -ceq $copy -or $other.Length -ne $copy.Length){throw '无法验证不同构建'}
[IO.File]::WriteAllText("$root\INF\oem157.inf",$other,[Text.Encoding]::Unicode)
Test-DriverCopy '同型号同版本但不同构建' $hash 2
[IO.File]::WriteAllText("$root\INF\oem157.inf",$copy,[Text.Encoding]::Unicode)
Test-DriverCopy '错误的恢复卡摘要' ('A'*64) 2
Copy-Item -LiteralPath "$Stage\Candidate.inf" -Destination "$root\INF\oem158.inf"
Test-DriverCopy '存在两个完全相同的包' $hash 2
[IO.File]::AppendAllText("$root\INF\oem157.inf",'x')
[IO.File]::AppendAllText("$root\INF\oem158.inf",'x')
Test-DriverCopy '文件内容已更改' $hash 2
foreach($name in 'DriveBufferBoot.exe','DriveBufferBoot.dll','DriveBufferBoot.deps.json',
    'DriveBufferBoot.runtimeconfig.json','System.ServiceProcess.ServiceController.dll',
    'CandidateControl.exe','DriveRecovery.exe','receipt.p7m','driver\DriveBufferCandidate.sys',
    'driver\DriveBufferCandidate.cat','driver\Candidate.inf'){
    [IO.File]::Copy((Join-Path $source $name),(Join-Path $root $name),$false)
}
[IO.File]::WriteAllText("$root\driver\Extra.inf",'')
Test-ReceiptRejection '混入额外 INF' '延后安装目录'
[IO.File]::Delete("$root\driver\Extra.inf")
[IO.File]::AppendAllText("$root\driver\DriveBufferCandidate.sys",'!')
Test-ReceiptRejection '驱动字节被改动' '文件摘要不符 driver/DriveBufferCandidate.sys'
[IO.File]::AppendAllText("$root\CandidateControl.exe",'!')
Test-ReceiptRejection '控制器字节被改动' '文件摘要不符 CandidateControl.exe'
# 保留根目录和变更文件可导致下次误用。只清理本次创建的固定清单，不做递归删除。
foreach($name in 'DriveBufferBoot.exe','DriveBufferBoot.dll','DriveBufferBoot.deps.json',
    'DriveBufferBoot.runtimeconfig.json','System.ServiceProcess.ServiceController.dll',
    'CandidateControl.exe','DriveRecovery.exe','receipt.p7m','driver\DriveBufferCandidate.sys',
    'driver\DriveBufferCandidate.cat','driver\Candidate.inf','Candidate.inf',
    'INF\oem157.inf','INF\oem158.inf','INF\oembak.inf'){
    [IO.File]::Delete((Join-Path $root $name))
}
[IO.Directory]::Delete("$root\INF")
[IO.Directory]::Delete("$root\driver")
[IO.Directory]::Delete($root)
Write-Output '回放临时副本已清理，未运行 DISM 或写入任何系统配置。'
