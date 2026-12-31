param(
    [string]$Work='D:\CodexData\DriveBuffer',
    [ValidateSet('Tests','Bench','Driver','Desktop','Check','Boot','All')][string]$Target='All'
)
$ErrorActionPreference='Stop'
Set-Location -LiteralPath $PSScriptRoot
$bin=Join-Path $Work 'bin'
$env:TEMP=Join-Path $Work 'temp'
$env:TMP=$env:TEMP
$env:DOTNET_CLI_HOME=$Work
$env:DOTNET_NOLOGO='1'
$env:DOTNET_CLI_TELEMETRY_OPTOUT='1'
$env:NUGET_PACKAGES=Join-Path $Work 'packages'
New-Item -ItemType Directory -Force -Path $bin,$env:TEMP | Out-Null
function Invoke-CheckedProgram([string]$Program,[string[]]$Parameters) {
    & $Program @Parameters
    if ($LASTEXITCODE -ne 0) {throw "$Program 失败，退出码 $LASTEXITCODE"}
}
if ($Target -in 'Boot','All') {
    Invoke-CheckedProgram dotnet.exe @('publish','boot\DriveBoot.csproj','-c','Release','--artifacts-path',"$Work\dotnet",'-o',"$Work\boot")
}
if ($Target -in 'Boot','Tests','All') {
    Invoke-CheckedProgram dotnet.exe @('build','tests\BootTests','-c','Release','--artifacts-path',"$Work\dotnet")
    Invoke-CheckedProgram "$Work\dotnet\bin\BootTests\release_win-x64\BootTests.exe" @()
    if ($Target -eq 'Boot') {return}
}
if ($Target -in 'Check','All') {
    Invoke-CheckedProgram dotnet.exe @('publish','check\DriveCheck.csproj','-c','Release','--artifacts-path',"$Work\dotnet",'-o',"$Work\check")
    if ($Target -eq 'Check') {return}
}
if ($Target -in 'Tests','All') {
    Invoke-CheckedProgram dotnet.exe @('build','tests\PreflightTests','-c','Release','--artifacts-path',"$Work\dotnet")
    Invoke-CheckedProgram "$Work\dotnet\bin\PreflightTests\release_win-x64\PreflightTests.exe" @()
}
$vs = & "$([Environment]::GetFolderPath('ProgramFilesX86'))\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products '*' -property installationPath
$vc = (Get-ChildItem -Directory -Path "$vs\VC\Tools\MSVC\*" | Sort-Object Name -Descending | Select-Object -First 1).FullName
$sdkroot = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$sdk = (Get-ChildItem -Directory -Path "$sdkroot\Include\10.*" | Where-Object {Test-Path "$sdkroot\Lib\$($_.Name)\um\x64\kernel32.lib"} | Sort-Object Name -Descending | Select-Object -First 1).Name
$tools = "$vc\bin\Hostx64\x64"
$env:Path = "$tools;$env:Path"
$crt=$vc
if (!(Test-Path -LiteralPath "$vc\include\vector")) {
    $crt=Join-Path "$Work\crt\Contents\VC\Tools\MSVC" (Split-Path $vc -Leaf)
    if (!(Test-Path -LiteralPath "$crt\include\vector")) {throw "缺少 MSVC x64 的 CRT 头文件和库，请安装 C++ 桌面开发或运行 prepare.ps1。"}
}
$env:INCLUDE="$crt\include;$sdkroot\Include\$sdk\ucrt;$sdkroot\Include\$sdk\shared;$sdkroot\Include\$sdk\um"
$env:LIB="$crt\lib\x64;$sdkroot\Lib\$sdk\ucrt\x64;$sdkroot\Lib\$sdk\um\x64"
if (!(Test-Path "$crt\lib\x64\oldnames.lib")) { $env:_LINK_="/NODEFAULTLIB:oldnames.lib" }
$common = @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/EHsc','/std:c++20','/permissive-','/Icore',"/Fo$bin\")
if ($Target -in 'Tests','Bench','Desktop','All') {
    if (Test-Path 'core\cache.c') {
        Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/c','core\cache.c',"/Fo$bin\cache.obj")
        Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/c','core\policy.c',"/Fo$bin\policy.obj")
    }
}
if ($Target -in 'Tests','All') {
    Invoke-CheckedProgram cl.exe ($common + @('tests\core_tests.cpp',"$bin\cache.obj","$bin\policy.obj","/Fe$bin\CoreTests.exe"))
    Invoke-CheckedProgram "$bin\CoreTests.exe" @()
    Invoke-CheckedProgram cl.exe ($common + @('tests\dual_tests.cpp','core\budget.c','core\pairgate.c',"/Fe$bin\DualTests.exe"))
    Invoke-CheckedProgram "$bin\DualTests.exe" @()
    Invoke-CheckedProgram cl.exe ($common + @('tests\guard_tests.cpp','core\budget.c',"/Fe$bin\GuardTests.exe"))
    Invoke-CheckedProgram "$bin\GuardTests.exe" @()
}
if ($Target -in 'Bench','Desktop','All') {
    Invoke-CheckedProgram cl.exe ($common + @('bench\bench.cpp','core\budget.c','core\pairgate.c',"$bin\cache.obj","$bin\policy.obj","/Fe$bin\DriveBench.exe"))
    Invoke-CheckedProgram cl.exe ($common + @('/DDB_PAIR_ONLY','bench\bench.cpp','core\budget.c','core\pairgate.c',"$bin\cache.obj","$bin\policy.obj","/Fe$bin\DrivePair.exe"))
    if($Target -eq 'All'){Copy-Item -LiteralPath "$bin\DrivePair.exe" -Destination "$Work\check" -Force}
}
if ($Target -in 'Driver','All') { & "$PSScriptRoot\driver\build-driver.ps1" -Work $Work -Vc $vc -Bin $bin }
if ($Target -in 'Desktop','All') {
    Invoke-CheckedProgram dotnet.exe @('publish','desktop\DriveBuffer.csproj','-c','Release','--artifacts-path',"$Work\dotnet",'-o',"$Work\app")
    Copy-Item -LiteralPath "$bin\DriveBench.exe" -Destination "$Work\app" -Force
}
