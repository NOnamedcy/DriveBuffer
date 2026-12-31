# 仅使用本机存储和 CIM 的读取命令。此脚本也作为资源嵌入检查器，结果只写入标准输出。
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[System.Text.UTF8Encoding]::new($false)
$physical=@(Get-PhysicalDisk)
$disks=@(Get-Disk)
$partitions=@(Get-Partition)
$volumes=@(Get-Volume)
$paging=@(Get-CimInstance -ClassName Win32_PageFileUsage)
$settings=@(Get-CimInstance -ClassName Win32_PageFileSetting)
$auto=[bool](Get-CimInstance -ClassName Win32_ComputerSystem).AutomaticManagedPagefile
$known=$true
foreach($entry in $paging+$settings) {
    if($entry.Name -notin 'C:\pagefile.sys','G:\pagefile.sys'){$known=$false}
}
$gSetting=@($settings | Where-Object {$_.Name -eq 'G:\pagefile.sys'})
$gActive=@($paging | Where-Object {$_.Name -eq 'G:\pagefile.sys'})
$gMin=0L
$gMax=0L
if($gSetting.Count -ne $gActive.Count -or $gSetting.Count -gt 1){$known=$false}
if($gSetting.Count -eq 1){
    $gMin=[long]$gSetting[0].InitialSize
    $gMax=[long]$gSetting[0].MaximumSize
    if($auto){$known=$false}
}
$services=@(Get-CimInstance -ClassName Win32_SystemDriver -Filter "Name = 'DriveBufferLab' OR Name = 'DriveBuffer' OR Name = 'DriveBufferCandidate'")
$items=foreach($letter in @('D','F','G')){
    $parts=@($partitions | Where-Object { [string]$_.DriveLetter -eq $letter })
    $vol=@($volumes | Where-Object { [string]$_.DriveLetter -eq $letter })
    if($parts.Count -ne 1 -or $vol.Count -ne 1){continue}
    $p=$parts[0]
    $v=$vol[0]
    $match=@($disks | Where-Object { $_.Number -eq $p.DiskNumber })
    if($match.Count -ne 1){continue}
    $d=$match[0]
    $media=@($physical | Where-Object { $_.UniqueId -and $_.UniqueId -eq $d.UniqueId })
    $medium=if($media.Count -eq 1){[string]$media[0].MediaType}else{'Unknown'}
    $related=@($partitions | Where-Object { $_.DiskNumber -eq $d.Number })
    $pageMiB=0L
    foreach($file in $paging) {
        $where=@($partitions | Where-Object { [string]$_.DriveLetter -eq $file.Name.Substring(0,1) })
        if($where.Count -ne 1){throw '无法确认分页文件所在物理盘'}
        if($where[0].DiskNumber -eq $d.Number){$pageMiB+=[long]$file.AllocatedBaseSize}
    }
    $extra=@($related | Where-Object { $_.Type -eq 'System' -or $_.Type -eq 'Reserved' })
    $protect=($d.IsSystem -or $d.IsBoot -or $p.IsSystem -or $p.IsBoot -or
        @($related | Where-Object { $_.IsBoot -or $_.IsSystem }).Count -gt 0)
    $good=($d.HealthStatus -eq 'Healthy' -and $v.HealthStatus -eq 'Healthy' -and
        $media.Count -eq 1 -and $media[0].HealthStatus -eq 'Healthy' -and
        $v.OperationalStatus -contains 'OK' -and $d.OperationalStatus -contains 'Online')
    [PSCustomObject]@{
        Letter=$letter
        Disk=[int]$d.Number
        MediumId=[string]$d.UniqueId
        VolumeId=[string]$v.UniqueId
        Model=[string]$d.FriendlyName
        Kind=$medium
        Bus=[string]$d.BusType
        Format=[string]$v.FileSystemType
        Fixed=($v.DriveType -eq 'Fixed')
        Online=(!$d.IsOffline -and !$p.IsOffline -and $d.OperationalStatus -contains 'Online')
        Healthy=[bool]$good
        Writable=(!$d.IsReadOnly -and !$p.IsReadOnly)
        System=[bool]$protect
        Extras=$extra.Count
        Start=[long]$p.Offset
        Length=[long]$p.Size
        Sector=[int]$d.LogicalSectorSize
        PhysicalSector=[int]$d.PhysicalSectorSize
        DataPartition=($p.Type -eq 'Basic' -or $p.Type -eq 'IFS')
        Free=[long]$v.SizeRemaining
        PageMiB=$pageMiB
        MinimumMiB=if($letter -eq 'G'){$gMin}else{0L}
        MaximumMiB=if($letter -eq 'G'){$gMax}else{0L}
    }
}
# 再次核对映射，避免在换盘时拼接两次不同的快照。
$last=@(Get-Partition)
foreach($item in $items) {
    $same=@($last | Where-Object { [string]$_.DriveLetter -eq $item.Letter -and
        $_.DiskNumber -eq $item.Disk -and $_.Offset -eq $item.Start -and $_.Size -eq $item.Length })
    if($same.Count -ne 1){throw '磁盘映射已变化'}
}
$matchesCount=0
$bind=@()
try {
    $bind=@(Get-DriveBufferModels)
    foreach($entry in $bind){
        if(@($items|Where-Object { $_.Letter -eq $entry.Letter -and $_.Disk -eq $entry.Disk -and
            $_.Start -eq $entry.Start -and $_.Length -eq $entry.Length }).Count -eq 1){$matchesCount++}
    }
} catch { $matchesCount=0 }
$bootTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
$candidate=@($services|Where-Object { $_.Name -eq 'DriveBufferCandidate' -and $_.State -eq 'Running' })
[PSCustomObject]@{
    Boot=$bootTime.ToUniversalTime().Ticks
    DriverPath=if($candidate.Count -eq 1){[string]$candidate[0].PathName}else{''}
    Volumes=@($items)
    ModelCount=$matchesCount
    Models=@($bind|ForEach-Object {$_.HardwareId})
    KnownPaging=[bool]$known
    Lab=(@($services | Where-Object { $_.Name -eq 'DriveBufferLab' }).Count -gt 0)
    Release=(@($services | Where-Object { $_.Name -in 'DriveBuffer','DriveBufferCandidate' }).Count -gt 0)
    Captured=(Get-Date -Format 'HH:mm:ss')
} | ConvertTo-Json -Compress -Depth 4
