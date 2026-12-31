# 仅对本项目实验驱动的独立副本做 Authenticode 测试签名。私钥不导出，证书不安装。
#Requires -Version 7.4
param([string]$Work='D:\CodexData\DriveBuffer',[switch]$Candidate,[switch]$LocalModels)
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
if($LocalModels -and !$Candidate){throw '本机匹配只适用于候选构建'}
$flavor=if($Candidate){'Candidate'}else{'Lab'}
$inputFolder=if($Candidate){Join-Path $Work 'candidate08'}else{Join-Path $Work 'lab'}
$marker=if($Candidate){'DriveBuffer\NoHardwareMatch08'}else{'DriveBuffer\IsolatedVhdOnly'}
$kit=Join-Path $Work 'microsoft.windows.wdk.x64\c'
$inf2cat=Join-Path $kit 'bin\10.0.26100.0\x86\Inf2Cat.exe'
$verify=Join-Path $kit 'tools\10.0.26100.0\x64\InfVerif.exe'
$signtool=(Get-ChildItem -Path "$([Environment]::GetFolderPath('ProgramFilesX86'))\Windows Kits\10\bin\10.*\x64\signtool.exe" |
    Sort-Object FullName -Descending|Select-Object -First 1).FullName
$infText=Get-Content -LiteralPath "$inputFolder\$flavor.inf" -Raw
if(!$signtool -or !$infText.Contains($marker) -or
    !$infText.Contains("DriveBuffer$flavor.sys") -or !(Test-Path -LiteralPath $inf2cat)){throw '缺少实验模板或签名工具。'}
$models=[regex]::Match($infText,'(?ms)^\[Models\.NTamd64[^\]]*\]\s*([^\[]+)')
if(!$models.Success -or $models.Groups[1].Value.Trim() -cne "%Label%=$flavor,$marker"){
    throw '签名副本仅允许唯一的占位硬件标识。'
}
$stage=Join-Path $Work ("signed08-$flavor-"+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
$sys=Join-Path $stage "DriveBuffer$flavor.sys"
$inf=Join-Path $stage "$flavor.inf"
$cat=Join-Path $stage "DriveBuffer$flavor.cat"
$binding=@()
if($LocalModels){
    . "$PSScriptRoot\LocalModels.ps1"
    $binding=@(Get-DriveBufferModels)
    $expected=[IO.File]::ReadAllText("$PSScriptRoot\Candidate.inf")
    if($expected.ReplaceLineEndings().Trim() -cne $infText.ReplaceLineEndings().Trim()){throw '候选构建和源模板不一致'}
    $null=New-DriveBufferModelText $infText $binding
}else{Copy-Item -LiteralPath "$inputFolder\$flavor.inf" -Destination $inf}
Copy-Item -LiteralPath "$inputFolder\DriveBuffer$flavor.sys" -Destination $sys

function Test-LabSignedMessage([string]$Path,[string]$Expected) {
    if([IO.Path]::GetExtension($Path) -eq '.sys') {
        # 拿到此 x64 PE 的首个 WIN_CERTIFICATE，再交给系统 CMS 实现进行签名校验。
        $reader=[IO.BinaryReader]::new([IO.File]::OpenRead($Path))
        try{
            $reader.BaseStream.Position=60
            $pe=$reader.ReadInt32()
            $reader.BaseStream.Position=$pe
            if($reader.ReadUInt32() -ne 0x4550){throw 'PE 文件头错误'}
            $reader.BaseStream.Position=$pe+24
            if($reader.ReadUInt16() -ne 0x20b){throw '要求 x64 PE32+ 格式'}
            $reader.BaseStream.Position=$pe+24+112+32
            $offset=$reader.ReadUInt32()
            $bound=$reader.ReadUInt32()
            if(!$offset -or $bound -lt 8 -or [long]$offset+$bound -gt $reader.BaseStream.Length){throw '证书表范围错误'}
            $reader.BaseStream.Position=$offset
            $size=$reader.ReadUInt32()
            if($size -le 8 -or $size -gt $bound -or $reader.ReadUInt16() -ne 512 -or $reader.ReadUInt16() -ne 2){throw '证书记录错误'}
            $bytes=$reader.ReadBytes($size-8)
        } finally {$reader.Dispose()}
    } else {$bytes=[IO.File]::ReadAllBytes($Path)}
    $message=[Security.Cryptography.Pkcs.SignedCms]::new()
    $message.Decode($bytes)
    $message.CheckSignature($true)
    if($message.SignerInfos.Count -ne 1 -or $message.SignerInfos[0].Certificate.Thumbprint -ne $Expected -or
       $message.SignerInfos[0].DigestAlgorithm.Value -ne '2.16.840.1.101.3.4.2.1'){throw '签名身份或摘要算法不符'}
    $sig=Get-AuthenticodeSignature -LiteralPath $Path
    if($sig.SignerCertificate.Thumbprint -ne $Expected -or $sig.Status -in 'NotSigned','HashMismatch','Valid'){
        throw "未得到预期的自签名状态 $($sig.Status)"
    }
    $log=(& $signtool verify /kp /v $Path 2>&1 | Out-String)
    $result=$LASTEXITCODE
    if(!$result -or $log -notmatch 'not trusted|不受信任|不信任'){throw "内核信任检查结果超出预期 $log"}
    [PSCustomObject]@{
        File=[IO.Path]::GetFileName($Path)
        Sha256=(Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
        CmsSignatureVerified=$true
        PolicyTrusted=$false
        WindowsStatus=[string]$sig.Status
        Detail=$sig.StatusMessage
        KernelPolicyExit=$result
    }
}

$key=[Security.Cryptography.RSA]::Create(3072)
$cert=$null
try{
    $req=[Security.Cryptography.X509Certificates.CertificateRequest]::new(
        "CN=DriveBuffer Local $flavor 0.8 - Test Only",$key,[Security.Cryptography.HashAlgorithmName]::SHA256,
        [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $oids=[Security.Cryptography.OidCollection]::new()
    [void]$oids.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
    $req.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($oids,$true))
    $req.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new(
        [Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature,$true))
    $req.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($false,$false,0,$true))
    $cert=$req.CreateSelfSigned([DateTimeOffset]::Now.AddMinutes(-5),[DateTimeOffset]::Now.AddDays(30))
    $identity=$cert.Thumbprint
    # 顺序必须为签名 SYS、按签后的文件重新制作目录、签名 CAT。不能沿用原始目录。
    $null=Set-AuthenticodeSignature -LiteralPath $sys -Certificate $cert -IncludeChain Signer -HashAlgorithm SHA256
    $sysResult=Test-LabSignedMessage $sys $identity
    if($LocalModels){
        # 将签名后的 SYS 摘要绑定到该次构建的模板，防止两个同版本候选共用恢复卡。
        $local=New-DriveBufferModelText $infText $binding $sysResult.Sha256
        [IO.File]::WriteAllText($inf,$local,[Text.Encoding]::Unicode)
    }
    & $verify /w $inf | Out-Host
    if($LASTEXITCODE){throw 'INF 检查失败'}
    & $inf2cat "/driver:$stage" '/os:10_NI_X64,10_GE_X64' | Out-Host
    if($LASTEXITCODE){throw '生成驱动目录失败'}
    $null=Set-AuthenticodeSignature -LiteralPath $cat -Certificate $cert -IncludeChain Signer -HashAlgorithm SHA256
    $catResult=Test-LabSignedMessage $cat $identity
    # 用 Windows 的目录验证器对照两个成员的 SHA-256。未在系统中安装信任根，预期策略仍拒绝。
    foreach($member in $sys,$inf){
        $log=(& $signtool verify /v /hash SHA256 /kp /c $cat $member 2>&1 | Out-String)
        if(!$LASTEXITCODE -or $log -notmatch 'File is signed in catalog|已在目录中签名' -or
            $log -notmatch 'not trusted|不受信任|不信任'){throw "目录成员或策略不符合预期 $log"}
    }
    foreach($store in 'Cert:\CurrentUser\My','Cert:\CurrentUser\Root','Cert:\CurrentUser\TrustedPublisher',
                      'Cert:\LocalMachine\My','Cert:\LocalMachine\Root','Cert:\LocalMachine\TrustedPublisher'){
        if(Test-Path -LiteralPath "$store\$identity"){throw '意外发现系统证书库中存在本次短期证书'}
    }
    if($LocalModels){
        # 私钥仅在内存中使用。独立目录中的驱动子目录仅包含延后匹配必需的三个文件。
        $runtime="$stage-runtime"
        New-Item -ItemType Directory -Path "$runtime\driver" | Out-Null
        $files=[ordered]@{}
        foreach($file in 'DriveBufferBoot.exe','DriveBufferBoot.dll','DriveBufferBoot.runtimeconfig.json',
            'DriveBufferBoot.deps.json','System.ServiceProcess.ServiceController.dll','CandidateControl.exe','DriveRecovery.exe',
            'driver/Candidate.inf','driver/DriveBufferCandidate.sys','driver/DriveBufferCandidate.cat'){
            $src=if($file.StartsWith('driver/')){Join-Path $stage $file.Substring(7)}
                elseif($file -in 'CandidateControl.exe','DriveRecovery.exe'){Join-Path "$Work\bin" $file}
                else{Join-Path "$Work\boot" $file}
            $dest=Join-Path $runtime $file
            [IO.File]::Copy($src,$dest,$false)
            $files[$file]=(Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash
        }
        $metadata=[ordered]@{Version='0.8';Thumbprint=$identity;Files=$files}
        $raw=[Text.Encoding]::UTF8.GetBytes(($metadata|ConvertTo-Json -Depth 4 -Compress))
        $cms=[Security.Cryptography.Pkcs.SignedCms]::new([Security.Cryptography.Pkcs.ContentInfo]::new($raw),$false)
        $signer=[Security.Cryptography.Pkcs.CmsSigner]::new($cert)
        $signer.IncludeOption=[Security.Cryptography.X509Certificates.X509IncludeOption]::EndCertOnly
        $signer.DigestAlgorithm=[Security.Cryptography.Oid]::new('2.16.840.1.101.3.4.2.1')
        $cms.ComputeSignature($signer)
        $cms.CheckSignature($true)
        [IO.File]::WriteAllBytes("$runtime\receipt.p7m",$cms.Encode())
        [IO.File]::WriteAllBytes("$runtime\public.cer",$cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert))
    }
    $report=[PSCustomObject]@{
        Subject=$cert.Subject
        Build=$flavor
        HardwareMatch=[bool]$LocalModels
        IntendedVolumes=@($binding|ForEach-Object Letter)
        InfModelsChecked=@($binding).Count
        PackageStaged=$false
        Thumbprint=$identity
        NotAfter=$cert.NotAfter.ToString('o')
        PrivateKeyExported=$false
        CertificateInstalled=$false
        DriverInstalled=$false
        CatalogMembersSha256Verified=$true
        InfSha256=(Get-FileHash -LiteralPath $inf -Algorithm SHA256).Hash
        Results=@($sysResult,$catResult)
    }
    $report | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$stage\签名核验.json" -Encoding utf8
} finally {
    if($cert){$cert.Dispose()}
    $key.Dispose()
}
Write-Output $stage
