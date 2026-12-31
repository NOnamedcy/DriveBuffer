# 此脚本只生成隔离实验用的扩展 INF 和目录文件，不安装驱动、不修改设备。
param(
    [Parameter(Mandatory)][ValidatePattern('^[D-Z]$')][string]$Letter,
    [ValidatePattern('^[D-Z]$')][string]$SecondLetter,
    [string]$Work='D:\CodexData\DriveBuffer'
)
$ErrorActionPreference='Stop'
$letters=@($Letter)
if($SecondLetter){$letters+=$SecondLetter}
if($letters -contains 'G'){throw 'G 专用于缓存，不接受为目标。'}
$drives=@(Get-CimInstance Win32_DiskDrive)
$selected=@(foreach($driveLetter in $letters) {
    $volume=Get-Volume -DriveLetter $driveLetter
    if($volume.FileSystemLabel -cne 'DB-LAB' -or $volume.FileSystem -ne 'NTFS'){throw '必须使用卷标 DB-LAB 的独立 NTFS 测试盘。'}
    $disk=Get-Partition -DriveLetter $driveLetter | Get-Disk
    if(@($disk).Count -ne 1 -or $disk.IsSystem -or $disk.IsBoot -or $disk.IsOffline -or $disk.IsReadOnly -or
        [int]$disk.BusType -ne 15){throw '只接受 Windows 直接挂载的非系统文件型虚拟磁盘。'}
    $wmi=@($drives|Where-Object Index -eq $disk.Number)
    if($wmi.Count -ne 1){throw '磁盘映射不唯一。'}
    $disk.Number
})
if(@($selected|Sort-Object -Unique).Count -ne $letters.Count){throw '必须选择不同的实验虚拟盘。'}
$inventory=foreach($drive in $drives){
    $ids=(Get-PnpDeviceProperty -InstanceId $drive.PNPDeviceID -KeyName DEVPKEY_Device_HardwareIds).Data
    if(!$ids){throw '无法完整读取硬件标识，终止制作。'}
    [PSCustomObject]@{ Number=$drive.Index; Ids=@($ids) }
}
$hardware=@(foreach($number in $selected) {
    $record=$inventory | Where-Object Number -eq $number
    $id=$record.Ids[0]
    if(!$id -or $id -notmatch '^SCSI\\Disk[0-9A-Za-z_.&\-]{12,180}$' -or $id -notmatch 'virtual|msft'){throw '拒绝通用或不支持的硬件标识。'}
    if(@($inventory|Where-Object {$_.Ids -contains $id -and $_.Number -notin $selected}).Count -ne 0){
        throw '同一标识还匹配本次未选择的设备。请隔离测试环境。'
    }
    $id
})
$hardware=@($hardware|Sort-Object -Unique)
$lab=Join-Path $Work 'lab'
$stage=Join-Path $Work ("VhdLab-"+[guid]::NewGuid().ToString('N'))
$tools=Join-Path $Work 'microsoft.windows.wdk.x64\c'
New-Item -ItemType Directory -Path $stage | Out-Null
Copy-Item -LiteralPath "$lab\DriveBufferLab.sys" -Destination $stage
$src=Get-Content -LiteralPath "$PSScriptRoot\Lab.inf" -Raw -Encoding utf8
if(!$src.Contains('DriveBuffer\IsolatedVhdOnly')){throw 'INF 模板与当前版本不符。'}
$lines=@($hardware | ForEach-Object { '%Label%=Lab,'+$_ })
$src=$src.Replace('%Label%=Lab,DriveBuffer\IsolatedVhdOnly',($lines -join [Environment]::NewLine))
($src -replace '(?m)^; .*$','; 仅供隔离实验。硬件标识可能匹配将来添加的同型号虚拟磁盘。') | Set-Content -LiteralPath "$stage\Lab.inf" -Encoding Unicode
& "$tools\tools\10.0.26100.0\x64\infverif.exe" /w "$stage\Lab.inf"
if($LASTEXITCODE){throw 'InfVerif 校验失败。'}
& "$tools\bin\10.0.26100.0\x86\Inf2Cat.exe" "/driver:$stage" '/os:10_NI_X64,10_GE_X64'
if($LASTEXITCODE){throw '生成目录失败。'}
Write-Output "隔离测试包位于 $stage，仍未签名。绑定标识 $hardware。请在测试前复核范围。"
