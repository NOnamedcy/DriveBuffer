param([string]$Work,[string]$Vc,[string]$Bin)
$ErrorActionPreference='Stop'
$kit='10.0.26100.0'
$wdk=Join-Path $Work 'microsoft.windows.wdk.x64\c'
$sdkInc=Join-Path $Work "microsoft.windows.sdk.cpp\c\Include\$kit"
$kmdf='1.33'
if (!(Test-Path "$wdk\Include\$kit\km\wdm.h")) {throw '先运行 prepare.ps1 准备 WDK。'}
$candidate=Join-Path $Work 'candidate08'
New-Item -ItemType Directory -Force -Path $candidate | Out-Null
$lab=Join-Path $Work 'lab'
New-Item -ItemType Directory -Force -Path $lab | Out-Null
$flags=@('/nologo','/c','/O2','/W4','/WX','/Zl','/GS','/kernel','/utf-8','/Gz','/guard:cf',
    '/D_AMD64_','/DAMD64','/D_WIN64','/DWINNT=1','/DWINVER=0x0A00','/D_WIN32_WINNT=0x0A00',
    '/DNTDDI_VERSION=0x0A00000B','/DKMDF_VERSION_MAJOR=1','/DKMDF_VERSION_MINOR=33',
    '/Icore',"/I$wdk\Include\$kit\km","/I$wdk\Include\$kit\km\crt","/I$wdk\Include\wdf\kmdf\$kmdf",
    "/I$sdkInc\shared","/I$sdkInc\km","/I$sdkInc\ucrt","/I$wdk\Include\$kit\shared")
Invoke-CheckedProgram cl.exe ($flags + @('core\cache.c',"/Fo$Bin\kernelCache.obj"))
Invoke-CheckedProgram cl.exe ($flags + @('core\policy.c',"/Fo$Bin\kernelPolicy.obj"))
Invoke-CheckedProgram cl.exe ($flags + @('core\budget.c',"/Fo$Bin\kernelBudget.obj"))
Invoke-CheckedProgram cl.exe ($flags + @('driver\Filter.c',"/Fo$Bin\Filter.obj"))
Invoke-CheckedProgram link.exe @('/nologo','/NODEFAULTLIB','/MACHINE:X64','/DRIVER','/SUBSYSTEM:NATIVE,10.00','/ENTRY:FxDriverEntry','/INTEGRITYCHECK','/GUARD:CF','/DYNAMICBASE','/NXCOMPAT','/OPT:REF','/WX','/RELEASE',
    "/LIBPATH:$wdk\Lib\$kit\km\x64","/LIBPATH:$wdk\Lib\wdf\kmdf\x64\$kmdf",
    "$Bin\Filter.obj","$Bin\kernelCache.obj","$Bin\kernelPolicy.obj","$Bin\kernelBudget.obj",'WdfDriverEntry.lib','WdfLdr.lib','ntoskrnl.lib','hal.lib','wmilib.lib','wdmsec.lib','BufferOverflowFastFailK.lib',"/out:$lab\DriveBufferLab.sys")
Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/EHsc','/std:c++20','driver\Recovery.cpp',"/Fo$Bin\Recovery.obj","/Fe$Bin\DriveRecovery.exe")
# 实体盘构建使用独立协议、独立入口和不匹配设备的模板。没有安装步骤。
Invoke-CheckedProgram cl.exe ($flags + @('core\pairgate.c',"/Fo$Bin\kernelGate.obj"))
Invoke-CheckedProgram cl.exe ($flags + @('/DDB_NATIVE','driver\Filter.c',"/Fo$Bin\Candidate.obj"))
Invoke-CheckedProgram link.exe @('/nologo','/NODEFAULTLIB','/MACHINE:X64','/DRIVER','/SUBSYSTEM:NATIVE,10.00','/ENTRY:FxDriverEntry','/INTEGRITYCHECK','/GUARD:CF','/DYNAMICBASE','/NXCOMPAT','/OPT:REF','/WX','/RELEASE',
    "/LIBPATH:$wdk\Lib\$kit\km\x64","/LIBPATH:$wdk\Lib\wdf\kmdf\x64\$kmdf",
    "$Bin\Candidate.obj","$Bin\kernelCache.obj","$Bin\kernelPolicy.obj","$Bin\kernelGate.obj","$Bin\kernelBudget.obj",'WdfDriverEntry.lib','WdfLdr.lib','ntoskrnl.lib','hal.lib','wmilib.lib','wdmsec.lib','BufferOverflowFastFailK.lib',"/out:$candidate\DriveBufferCandidate.sys")
Get-Content 'driver\Candidate.inf' -Encoding utf8 | Set-Content -LiteralPath "$candidate\Candidate.inf" -Encoding Unicode
Invoke-CheckedProgram "$wdk\tools\$kit\x64\infverif.exe" @('/w',"$candidate\Candidate.inf")
Invoke-CheckedProgram "$wdk\bin\$kit\x86\inf2cat.exe" @("/driver:$candidate",'/os:10_NI_X64,10_GE_X64')
Get-Content 'driver\Lab.inf' -Encoding utf8 | Set-Content -LiteralPath "$lab\Lab.inf" -Encoding Unicode
Invoke-CheckedProgram "$wdk\tools\$kit\x64\infverif.exe" @('/w',"$lab\Lab.inf")
Invoke-CheckedProgram "$wdk\bin\$kit\x86\inf2cat.exe" @("/driver:$lab",'/os:10_NI_X64,10_GE_X64')
Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/c','core\budget.c',"/Fo$Bin\userBudget.obj")
Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/EHsc','/std:c++20','/Icore','driver\Control.cpp',"$Bin\userBudget.obj","/Fo$Bin\Control.obj","/Fe$lab\LabControl.exe")
Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/c','core\pairgate.c',"/Fo$Bin\userGate.obj")
Invoke-CheckedProgram cl.exe @('/nologo','/utf-8','/W4','/WX','/O2','/MT','/EHsc','/std:c++20','/Icore','/DDB_NATIVE','driver\Control.cpp',"$Bin\userBudget.obj","$Bin\userGate.obj","/Fo$Bin\NativeControl.obj","/Fe$Bin\CandidateControl.exe")
