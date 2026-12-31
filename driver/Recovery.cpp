#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>
#pragma comment(lib,"bcrypt.lib")
#pragma comment(lib,"advapi32.lib")

namespace fs=std::filesystem;
using std::wstring;
using std::string;

static void require(bool condition,const char* why){
    if(!condition)throw std::runtime_error(why);
}
static void plain(const fs::path& path,bool folder){
    DWORD a=GetFileAttributesW(path.c_str());
    require(a!=INVALID_FILE_ATTRIBUTES && !(a&FILE_ATTRIBUTE_REPARSE_POINT) &&
        bool(a&FILE_ATTRIBUTE_DIRECTORY)==folder,"路径不存在或包含重解析点");
}
static bool published(const wstring& name){
    return name.size()>=8 && name.size()<=16 && name.starts_with(L"oem") && name.ends_with(L".inf") &&
        std::all_of(name.begin()+3,name.end()-4,[](wchar_t c){return c>=L'0'&&c<=L'9';});
}
static wstring verify(const fs::path& file,const wstring& expected){
    plain(file,false);
    const auto length=fs::file_size(file);
    require(length>=1024 && length<=65536 && !(length%2),"模板大小不符");
    std::vector<wchar_t> chars(static_cast<size_t>(length)/2);
    std::ifstream input(file,std::ios::binary);
    require(bool(input.read(reinterpret_cast<char*>(chars.data()),static_cast<std::streamsize>(length))),"无法读取模板");
    const wstring text(chars.begin(),chars.end());
    const wstring tag=L"\xfeff; 盘缓驱动 SHA256 ";
    require(text.starts_with(tag) && text.find(L"\r\n")==tag.size()+64 && text.find(L"ExtensionId={fc88e5db-ec8e-46f9-a19c-34bfe813e267}")!=wstring::npos &&
        text.find(L"AddFilter=DriveBufferCandidate,,Upper")!=wstring::npos &&
        text.find(L"0.8.0.0")!=wstring::npos && text.find(L"NoHardwareMatch")==wstring::npos,"不是本机盘缓 0.8 扩展");
    BCRYPT_ALG_HANDLE handle=nullptr;
    require(BCryptOpenAlgorithmProvider(&handle,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"无法启用系统摘要校验");
    UCHAR digest[32]{};
    NTSTATUS status=BCryptHash(handle,nullptr,0,reinterpret_cast<PUCHAR>(chars.data()),static_cast<ULONG>(length),digest,32);
    BCryptCloseAlgorithmProvider(handle,0);
    require(status>=0,"摘要计算失败");
    wstring hash;
    for(auto b:digest){hash+=L"0123456789ABCDEF"[b>>4];hash+=L"0123456789ABCDEF"[b&15];}
    require(hash==expected,"恢复卡上记录的摘要不符");
    return text;
}
static wstring scan(const fs::path& folder,const wstring& original){
    plain(folder,true);
    wstring current;
    for(const auto& entry:fs::directory_iterator(folder)){
        auto name=entry.path().filename().wstring();
        if(!published(name))continue;
        plain(entry.path(),false);
        const auto length=entry.file_size();
        if(length!=original.size()*2)continue;
        wstring copy(original.size(),0);
        std::ifstream in(entry.path(),std::ios::binary);
        require(bool(in.read(reinterpret_cast<char*>(copy.data()),static_cast<std::streamsize>(length))),"无法核对离线模板");
        if(copy!=original)continue;
        require(current.empty(),"发现多份相同驱动包，拒绝自动选择");
        current=name;
    }
    require(!current.empty(),"未找到完全相同的已发布驱动包");
    return current;
}
static void inhibit(const fs::path& home){
    auto flag=home/L"STOP.flag";
    HANDLE file=CreateFileW(flag.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_FLAG_WRITE_THROUGH,nullptr);
    if(file==INVALID_HANDLE_VALUE){
        require(GetLastError()==ERROR_FILE_EXISTS,"无法创建停用标记");
        plain(flag,false);
        return;
    }
    DWORD actual=0;
    bool ok=WriteFile(file,"STOP",4,&actual,nullptr)&&actual==4&&FlushFileBuffers(file);
    CloseHandle(file);
    require(ok,"无法确认停用标记已落盘");
}
static int removeDriver(const wstring& root,const wstring& name){
    wchar_t path[MAX_PATH]{};
    UINT count=GetSystemDirectoryW(path,MAX_PATH);
    require(count>0 && count<MAX_PATH,"恢复环境路径异常");
    auto dism=fs::path(path)/L"dism.exe";
    plain(dism,false);
    wstring command=L"\""+dism.wstring()+L"\" /Image:"+root+L" /Remove-Driver /Driver:"+name;
    STARTUPINFOW startup{};
    startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    require(CreateProcessW(dism.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,path,&startup,&process)!=0,
        "恢复环境未能启动 DISM");
    CloseHandle(process.hThread);
    DWORD code=1;
    bool finished=WaitForSingleObject(process.hProcess,INFINITE)==WAIT_OBJECT_0 &&
        GetExitCodeProcess(process.hProcess,&code);
    CloseHandle(process.hProcess);
    require(finished && code==0,"请核对 DISM 返回结果与离线驱动清单，勿重复盲试");
    std::cout<<"DISM 已返回成功，请重新核对离线驱动清单，暂不更改签名条件。\n";
    return 0;
}
int wmain(int argc,wchar_t** argv){
    SetConsoleOutputCP(CP_UTF8);
    try{
        if(argc==1){
            std::cout<<"盘缓 0.8 应急助手。仅在恢复环境使用。先按恢复卡核对 Windows 分区和 INF 摘要。\n";
            return 0;
        }
        require(argc==4 || argc==5,"参数不完整");
        const wstring op=argv[1],target=argv[2],hash=argv[3];
        require(hash.size()==64,"需要本次 INF 的 SHA256");
        // 回放入口只读独立的样例目录，无权进入停用和 DISM 分支。
        if(op==L"--scan-copy" && argc==4){
            const fs::path base=target;
            const auto original=verify(base/L"Candidate.inf",hash);
            std::wcout<<scan(base/L"INF",original)<<L"\n";
            return 0;
        }
        require((argc==4 && (op==L"--inspect" || op==L"--inhibit")) ||
            (argc==5 && op==L"--remove" && published(argv[4])),"操作或发布名不正确");
        require(target.size()==1 && target[0]>=L'A' && target[0]<=L'Z',"请先确认离线系统盘符");
        HKEY pe=nullptr;
        require(RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control\\MiniNT",0,KEY_READ,&pe)==ERROR_SUCCESS,
            "仅允许在 WinRE 或 WinPE 操作脱机 Windows");
        RegCloseKey(pe);
        wchar_t live[MAX_PATH]{};
        auto n=GetWindowsDirectoryW(live,MAX_PATH);
        const wstring root=target+L":\\";
        require(n>3 && n<MAX_PATH && _wcsnicmp(live,root.c_str(),3)!=0 &&
            GetDriveTypeW(root.c_str())==DRIVE_FIXED,"禁止操作当前系统、网络盘或可移动盘");
        const auto windows=fs::path(root)/L"Windows";
        auto programs=fs::path(root)/L"Program Files";
        auto home=programs/L"DriveBuffer08";
        plain(windows,true);plain(windows/L"System32",true);plain(windows/L"System32"/L"config",true);
        plain(windows/L"System32"/L"config"/L"SYSTEM",false);
        plain(programs,true);plain(home,true);plain(home/L"driver",true);
        const auto original=verify(home/L"driver"/L"Candidate.inf",hash);
        if(op==L"--inhibit"){
            inhibit(home);
            std::cout<<"已禁止控制器自动启用。驱动仍需单独核实。\n";
            return 0;
        }
        const auto publishedName=scan(windows/L"INF",original);
        if(op==L"--inspect"){
            std::wcout<<publishedName<<L"\n";
            return 0;
        }
        require(publishedName==argv[4],"指定发布名与唯一匹配结果不同");
        inhibit(home);
        return removeDriver(root,publishedName);
    }catch(const std::exception& e){
        std::cerr<<"应急操作中止。"<<e.what()<<"\n";
        return 2;
    }
}
