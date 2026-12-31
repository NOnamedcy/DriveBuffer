# 仅核验候选模板及只读入口，不连接或启动驱动，不分配样本空间。
param([string]$Work='D:\CodexData\DriveBuffer')
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
$ctrl=Join-Path $Work 'bin\CandidateControl.exe'
$inf=Get-Content -LiteralPath "$Work\candidate08\Candidate.inf" -Raw
if(!$inf.Contains('%Label%=Candidate,DriveBuffer\NoHardwareMatch08') -or
    $inf -match '(?i)SCSI\\Disk|GenDisk|IDE\\Disk|UpperFilters|LowerFilters' -or
    !$inf.Contains('AddFilter=DriveBufferCandidate,,Upper')){ throw '驱动模板不符合候选包约束' }
function Get-DriveBufferStatus {
    $disks=@(Get-Disk)
    $partitions=@(Get-Partition -DriveLetter D,F,G)
    $volumes=@(Get-Volume -DriveLetter D,F,G)
    $paging=@(Get-CimInstance Win32_PageFileUsage)
    $drivers=@(Get-CimInstance Win32_SystemDriver -Filter "Name = 'DriveBuffer' OR Name = 'DriveBufferLab' OR Name = 'DriveBufferCandidate'")
    if($drivers.Count -ne 0){throw '发现同名服务，当前回归要求不加载驱动'}
    $seen=@()
    foreach($letter in 'D','F','G') {
        $p=@($partitions | Where-Object { $_.DriveLetter -eq $letter })
        $v=@($volumes | Where-Object { $_.DriveLetter -eq $letter })
        $d=@($disks | Where-Object { $_.Number -eq $p[0].DiskNumber })
        if($d.Count -ne 1 -or $p.Count -ne 1 -or $v.Count -ne 1 -or $p[0].IsOffline -or $d[0].IsOffline -or
            $d[0].IsBoot -or $d[0].IsSystem -or $d[0].HealthStatus -ne 'Healthy' -or $v[0].HealthStatus -ne 'Healthy' -or
            $v[0].FileSystem -ne 'NTFS' -or $seen -contains $d[0].Number){throw "$letter 设备检查失败"}
        $seen+=$d[0].Number
        $page=0L
        foreach($item in $paging) { if($item.Name.StartsWith($letter+':',[StringComparison]::OrdinalIgnoreCase)){$page+=$item.AllocatedBaseSize} }
        [PSCustomObject]@{Letter=$letter;Disk=$d[0].Number;Start=$p[0].Offset;Size=$p[0].Size;PageMiB=$page;Health='在线且健康'}
    }
}
function Invoke-DriveBufferInspect([string]$Mode) {
    $psi=[Diagnostics.ProcessStartInfo]::new($ctrl)
    $psi.UseShellExecute=$false
    $psi.RedirectStandardError=$true
    $psi.RedirectStandardOutput=$true
    $psi.CreateNoWindow=$true
    $psi.StandardOutputEncoding=[Text.Encoding]::UTF8
    $psi.StandardErrorEncoding=[Text.Encoding]::UTF8
    if($Mode){$psi.ArgumentList.Add($Mode)}
    $p=[Diagnostics.Process]::Start($psi)
    try{
        $data=$p.StandardOutput.ReadToEndAsync()
        $errorText=$p.StandardError.ReadToEndAsync()
        if(!$p.WaitForExit(30000)){throw '候选只读检查超时'}
        if($p.ExitCode -ne 2){throw '缺少已加载驱动时应拒绝启用'}
        $data.Result.Trim()+[Environment]::NewLine+$errorText.Result.Trim()
    } finally {$p.Dispose()}
}
$before=@(Get-DriveBufferStatus)
$check=Invoke-DriveBufferInspect 'inspect'
if($check -cne (Invoke-DriveBufferInspect '')){throw '无参入口应等同只读检查'}
if((Invoke-DriveBufferInspect 'invalid') -notmatch '\(arguments\)'){throw '未拒绝未定义操作'}
$gConfig=@(Get-CimInstance Win32_PageFileSetting|Where-Object Name -eq 'G:\pagefile.sys')
$growth=0
if($before[2].PageMiB){
    if($gConfig.Count -ne 1 -or !$gConfig[0].InitialSize -or $before[2].PageMiB -lt $gConfig[0].InitialSize -or
        $before[2].PageMiB -gt $gConfig[0].MaximumSize){throw 'G 分页方案未知'}
    $growth=$gConfig[0].MaximumSize-$gConfig[0].InitialSize
}
if(!$check.Contains("增长预留 $growth MiB") -or $check -notmatch '\(service\)'){
    throw "分页增长核验未通过，或未因服务缺失而停止。$check"
}
foreach($i in 0,1){
    $v=$before[$i]
    $mib=if($i -eq 0){32}else{16}
    if(!$check.Contains("$($v.Letter)  物理盘 $($v.Disk)  起始 $($v.Start)  长度 $($v.Size)  配额 $mib GiB")){throw '源分区或容量不符'}
}
if(!$check.Contains("G  物理盘 $($before[2].Disk)  共 48 GiB")){throw '缓存盘总额不符'}
$after=@(Get-DriveBufferStatus)
if(($before|ConvertTo-Json -Compress) -cne ($after|ConvertTo-Json -Compress)){throw '设备或状态在检查过程中发生变化'}
$check
$after | Format-Table -AutoSize | Out-String
$remaining=@(Get-ChildItem -LiteralPath 'D:\CodexData\DriveBuffer','F:\','G:\' -Filter 'DriveBuffer-sample-*.tmp' -File -Force)
if($remaining.Count){throw '发现待核对的样本文件'}
'候选控制器只读检查通过。默认入口、固定容量、分区边界、在线状态和分页保护已核对。未发现盘缓驱动服务及残留样本。'
