param([string]$Work='D:\CodexData\DriveBuffer')
$ErrorActionPreference='Stop'
$env:DOTNET_CLI_HOME=$Work
$env:DOTNET_NOLOGO='1'
$env:DOTNET_CLI_TELEMETRY_OPTOUT='1'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
New-Item -ItemType Directory -Path $env:TEMP -Force | Out-Null
function Expand-CheckedPackage([string]$Name,[string]$Url,[string]$Sha,[string]$Target,[string]$Probe) {
    $dest=Join-Path $Work $Name
    if(!(Test-Path -LiteralPath $dest)) {
        & curl.exe --silent --show-error --fail --location --retry 3 --proto '=https' $Url --output $dest
        if($LASTEXITCODE){throw "$Name 下载失败"}
    }
    if((Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash -ne $Sha){throw "$Name 校验失败。请检查本地包。"}
    if($Name.EndsWith('.nupkg')){
        & dotnet nuget verify $dest --all
        if($LASTEXITCODE){throw "$Name 签名验证失败"}
    }
    $dir=Join-Path $Work $Target
    if(!(Test-Path -LiteralPath (Join-Path $dir $Probe))) {
        [IO.Compression.ZipFile]::ExtractToDirectory($dest,$dir,$true)
    }
    if(!(Test-Path -LiteralPath (Join-Path $dir $Probe))) {throw "未找到 $Probe"}
}
$version='10.0.26100.6584'
$pkgs=@(
    @('microsoft.windows.wdk.x64','C393D03DFB640B5C92F546B32F6770EF68CD3AAF691956E7D66D8E2C28A1B55E','c\Include\10.0.26100.0\km\wdm.h'),
    @('microsoft.windows.sdk.cpp','5D31B38205BDD9AC761B4CB39FBBC6B7209B01C11194324AFC674D7D119483A0','c\Include\10.0.26100.0\shared\ntdef.h')
)
foreach($pkg in $pkgs){
    $name="$($pkg[0]).$version.nupkg"
    Expand-CheckedPackage $name "https://api.nuget.org/v3-flatcontainer/$($pkg[0])/$version/$name" $pkg[1] $pkg[0] $pkg[2]
}
# 本机 Visual Studio 的编译器已就绪，但未安装同版本的头文件和静态库。按需解包到工作目录。
$vs=& "$([Environment]::GetFolderPath('ProgramFilesX86'))\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products '*' -property installationPath
$vc=(Get-ChildItem -Directory -Path "$vs\VC\Tools\MSVC\*" | Sort-Object Name -Descending | Select-Object -First 1).FullName
if(!(Test-Path -LiteralPath "$vc\include\vector")){
    if((Split-Path $vc -Leaf) -ne '14.50.35717'){throw '需要选择已安装 C++ 桌面开发组件的 Visual Studio。'}
    $packages=@(
        @('Headers','eef0996f-4334-4b1a-a344-4d13e27ac052','428bcda4a867056ab696aeca95b1057f5282aa9a8121481e7787fae7548efde2','include\vector'),
        @('x64.Desktop','439f6ef1-972b-4d0d-8989-f4db143181cd','5072bd8183709b8cd05b8406beed28698426ec98ee11037afbf771151e1c41ff','lib\x64\libcmt.lib')
    )
    foreach($p in $packages) {
        $name="Microsoft.VC.14.50.18.0.CRT.$($p[0]).base.vsix"
        $url="https://download.visualstudio.microsoft.com/download/pr/$($p[1])/$($p[2])/$name"
        Expand-CheckedPackage $name $url $p[2] 'crt' "Contents\VC\Tools\MSVC\14.50.35717\$($p[3])"
    }
}
Write-Output '构建依赖已就绪，没有安装驱动或修改系统组件。'
