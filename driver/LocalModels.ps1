# 只生成内存中的设备匹配清单，不调用设备安装、启动、卸载或重启接口。
function Get-DriveBufferModels {
    $ErrorActionPreference='Stop'
    $pnp=@(Get-CimInstance -ClassName Win32_DiskDrive)
    $disks=@(Get-Disk)
    $parts=@(Get-Partition)
    $media=@(Get-PhysicalDisk)
    $volumes=@(Get-Volume)
    $all=foreach($node in $pnp){
        $path="HKLM:\SYSTEM\CurrentControlSet\Enum\$($node.PNPDeviceID)"
        $dev=Get-ItemProperty -LiteralPath $path
        if(!$dev.HardwareID){throw '无法完整取得磁盘硬件标识'}
        [pscustomobject]@{
            Disk=$node.Index
            Ids=@($dev.HardwareID)+@($dev.CompatibleIDs)
            First=$dev.HardwareID[0]
            Driver=$dev.Service
        }
    }
    $seen=@()
    $mapping=foreach($letter in 'C','G','D','F'){
        $p=@($parts | Where-Object { $_.DriveLetter -eq $letter })
        $v=@($volumes | Where-Object { $_.DriveLetter -eq $letter })
        if($p.Count -ne 1 -or $v.Count -ne 1 -or $v[0].FileSystem -ne 'NTFS' -or
           $v[0].HealthStatus -ne 'Healthy' -or $p[0].IsOffline -or $p[0].IsReadOnly){throw "$letter 不是唯一可用卷"}
        $number=$p[0].DiskNumber
        $d=@($disks | Where-Object { $_.Number -eq $number })
        $id=@($all | Where-Object { $_.Disk -eq $number })
        if($seen -contains $number -or $d.Count -ne 1 -or $id.Count -ne 1 -or
           $d[0].HealthStatus -ne 'Healthy' -or $d[0].IsOffline -or $d[0].IsReadOnly){throw '设备不唯一或状态不符'}
        $seen+=$number
        if($letter -eq 'C'){
            if(!$d[0].IsBoot){throw '系统盘映射变化'}
            continue
        }
        if($d[0].IsSystem -or $d[0].IsBoot -or $p[0].Type -notin 'Basic','IFS'){throw '禁止使用系统或保留卷'}
        $phys=@($media|Where-Object {$_.UniqueId -and $_.UniqueId -eq $d[0].UniqueId})
        if($phys.Count -ne 1 -or $phys[0].HealthStatus -ne 'Healthy'){throw '无法确认物理介质'}
        if($letter -eq 'G'){
            if($d[0].BusType -ne 'NVMe' -or $phys[0].MediaType -ne 'SSD'){throw '缓存介质不符'}
            continue
        }
        $first=$id[0].First
        if($d[0].BusType -ne 'SATA' -or $phys[0].MediaType -ne 'HDD' -or $id[0].Driver -ne 'disk' -or
            $first -notmatch '^SCSI\\DiskATA[A-Za-z0-9_.-]{20,72}$' -or
            @($all | Where-Object {$_.Ids -contains $first}).Count -ne 1){throw "$letter 的设备专用标识缺失、过宽或有同型号重复设备"}
        [pscustomobject]@{ Letter=$letter; Disk=$number; HardwareId=$first; Start=$p[0].Offset; Length=$p[0].Size }
    }
    if(@($mapping).Count -ne 2){throw '需要两个独立目标'}
    $mapping
}
function New-DriveBufferModelText([string]$Template,$Mapping,[string]$SignedHash='') {
    $needle='%Label%=Candidate,DriveBuffer\NoHardwareMatch08'
    if(@($Mapping).Count -ne 2 -or $Mapping[0].Letter -ne 'D' -or $Mapping[1].Letter -ne 'F' -or
        $Mapping[0].Disk -eq $Mapping[1].Disk -or $Mapping[0].HardwareId -eq $Mapping[1].HardwareId -or
        !$Template.Contains($needle) -or $Template -match '(?i)AddReg|UpperFilters|LowerFilters|GenDisk|SCSI\\Disk'){throw '候选模板或目标不符合限制'}
    $rows=foreach($model in $Mapping){
        if($model.HardwareId -notmatch '^SCSI\\DiskATA[A-Za-z0-9_.-]{20,72}$'){throw '拒绝通配符和通用硬件标识'}
        '%Label%=Candidate,'+$model.HardwareId
    }
    $text=$Template.Replace($needle,($rows -join [Environment]::NewLine)).Replace('仅用于候选包格式和签名验证。占位标识不匹配实体设备。','仅供本机离线匹配核验，未做内核验收，请勿安装。')
    if($SignedHash){
        if($SignedHash -cnotmatch '^[A-F0-9]{64}$'){throw '已签名驱动摘要格式不符'}
        $text='; 盘缓驱动 SHA256 '+$SignedHash+[Environment]::NewLine+$text
    }
    $text
}
