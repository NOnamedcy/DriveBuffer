# 本机设备包只允许离线核验。通过 Windows 的签名检查接口验证副本，不执行驱动。
param([string]$Work='D:\CodexData\DriveBuffer',[string]$Stage)
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
. "$PSScriptRoot\..\driver\LocalModels.ps1"
$Stage=[IO.Path]::GetFullPath($Stage)
if((Split-Path $Stage -Parent) -ne $Work -or (Split-Path $Stage -Leaf) -notmatch '^signed08-Candidate-[a-f0-9]{32}$'){
    throw '只读取独立的本机候选副本'
}
$source=Get-Content -LiteralPath "$PSScriptRoot\..\driver\Candidate.inf" -Raw
$models=@(Get-DriveBufferModels)
$local=Get-Content -LiteralPath "$Stage\Candidate.inf" -Raw
$sysHash=(Get-FileHash -LiteralPath "$Stage\DriveBufferCandidate.sys" -Algorithm SHA256).Hash
if($local.ReplaceLineEndings().Trim() -cne (New-DriveBufferModelText $source $models $sysHash).ReplaceLineEndings().Trim()){
    throw '硬件清单和设备副本不符'
}
foreach($bad in @('SCSI\Disk','GenDisk','SCSI\DiskATA*',$models[0].HardwareId)){
    $fake=$models[1].PSObject.Copy()
    $fake.HardwareId=$bad
    $denied=$false
    try{$null=New-DriveBufferModelText $source @($models[0],$fake)}catch{$denied=$true}
    if(!$denied){throw '未拒绝通用或重复设备标识'}
}
$report=Get-Content -LiteralPath "$Stage\签名核验.json" -Raw | ConvertFrom-Json
if(!$report.HardwareMatch -or $report.InfModelsChecked -ne 2 -or ($report.IntendedVolumes -join ',') -ne 'D,F' -or
    $report.PackageStaged -or $report.DriverInstalled -or $report.PrivateKeyExported -or $report.CertificateInstalled -or
    !$report.CatalogMembersSha256Verified -or $report.Results.Count -ne 2 -or
    $report.InfSha256 -ne (Get-FileHash -LiteralPath "$Stage\Candidate.inf").Hash){throw '签名记录或模板核对失败'}
$tool=(Get-ChildItem -Path "$([Environment]::GetFolderPath('ProgramFilesX86'))\Windows Kits\10\bin\10.*\x64\signtool.exe" |
    Sort-Object FullName -Descending | Select-Object -First 1).FullName
foreach($name in 'DriveBufferCandidate.sys','DriveBufferCandidate.cat'){
    $file=Join-Path $Stage $name
    $signed=@($report.Results | Where-Object File -eq $name)
    if($signed.Count -ne 1 -or !$signed[0].CmsSignatureVerified -or $signed[0].PolicyTrusted -or
        $signed[0].Sha256 -ne (Get-FileHash -LiteralPath $file).Hash){throw '签名与当前文件不符'}
    $verify=(& $tool verify /kp /v $file 2>&1 | Out-String)
    if(!$LASTEXITCODE -or $verify -notmatch 'not trusted|不受信任|不信任'){throw '系统未返回预期的自签名不受信任结果'}
}
$upper=(Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e967-e325-11ce-bfc1-08002be10318}').UpperFilters
[pscustomobject]@{
    Version='0.8'
    Models=@($models|Select-Object Letter,Disk,Start,Length)
    ExactModelRows=$true
    InfBoundToSignedDriver=$true
    DuplicateAndWildcardRejected=$true
    CatalogAndFileHashesVerified=$true
    ExistingUpperFilters=@($upper)
    SystemTrust=$false
    LoadedByThisCheck=$false
    RealTrafficVerified=$false
} | ConvertTo-Json -Depth 5
