using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Text.RegularExpressions;
using DriveCheck;

namespace DriveBufferBoot;
internal sealed class WindowsPort(Journal journal,Package package):IPort {
    internal const string Service="DriveBufferBoot08";
    internal const uint DeferredOnly=0x40;
    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("newdev.dll",EntryPoint="DiInstallDriverW",CharSet=CharSet.Unicode,ExactSpelling=true,SetLastError=true)]
    static extern bool DiInstallDriver(IntPtr owner,string directory,uint flags,out bool reboot);
    public bool Inhibited=>journal.Inhibited;
    public void Inhibit()=>journal.Inhibit();
    public void Save(Record state)=>journal.Save(state);
    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("kernel32.dll",ExactSpelling=true)]
    static extern uint GetOEMCP();
    internal static string Run(string exe,int seconds,params string[] args) {
        var settings=new ProcessStartInfo(exe){
            UseShellExecute=false,CreateNoWindow=true,WorkingDirectory=Environment.SystemDirectory,
            RedirectStandardOutput=true,RedirectStandardError=true,StandardOutputEncoding=Encoding.UTF8,
            StandardErrorEncoding=Encoding.UTF8
        };
        if(Path.GetFileName(exe).Equals("bcdedit.exe",StringComparison.OrdinalIgnoreCase)){
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            settings.StandardOutputEncoding=Encoding.GetEncoding((int)GetOEMCP());
        }
        foreach(string arg in args)settings.ArgumentList.Add(arg);
        using var child=Process.Start(settings)??throw new IOException("未启动子进程");
        var output=child.StandardOutput.ReadToEndAsync();
        var error=child.StandardError.ReadToEndAsync();
        if(!child.WaitForExit(seconds*1000)){
            try{child.Kill();}catch(InvalidOperationException){}
            throw new TimeoutException("控制命令超时");
        }
        if(child.ExitCode!=0)throw new IOException("控制命令没有成功，返回码 "+child.ExitCode);
        return output.GetAwaiter().GetResult().Trim();
    }
    string Control(string op,string session,int timeout){
        if(session.Length!=16 || session=="0000000000000000" || !session.All(Uri.IsHexDigit))
            throw new InvalidDataException("无效会话");
        Package.Plain(package.Controller);
        if(Package.Digest(package.Controller)!=package.Data.Files["CandidateControl.exe"])
            throw new InvalidDataException("控制器摘要不符");
        return Run(package.Controller,timeout,op,session);
    }
    public bool CheckAndStart(string session){
        if(Inhibited || !package.Trusted())return false;
        Control("start-pair",session,32);
        return true;
    }
    internal static Counts? ParsePulse(string result) {
        var parts=result.Split(' ');
        if(parts.Length!=2 || parts.Any(s=>s.Length==0||!s.All(char.IsAsciiDigit)) ||
           !ulong.TryParse(parts[0],out var d)||!ulong.TryParse(parts[1],out var f))return null;
        return new(d,f);
    }
    public Counts? Pulse(string session)=>Inhibited||!package.Trusted()?null:ParsePulse(Control("pulse-pair",session,7));
    public bool Stop(string session){Control("stop-pair",session,8);return true;}
    public void StageOnly(){
        if(Inhibited || !package.Trusted() || package.Root!=Journal.Home)throw new InvalidOperationException();
        Package.Read(package.Root,package.Pin);
        if(package.Published()!=null)throw new InvalidOperationException("该本机扩展已有发布记录");
        void SnapshotCard(string? published){
            using var stack=Microsoft.Win32.Registry.LocalMachine.OpenSubKey(
                @"SYSTEM\CurrentControlSet\Control\Class\{4d36e967-e325-11ce-bfc1-08002be10318}",false)
                ??throw new InvalidDataException("缺少原磁盘筛选器记录");
            var card=new{Version="0.8",Service,package.Pin,package.Thumbprint,package.End,
                InfSha256=package.Data.Files["driver/Candidate.inf"],Published=published,
                OriginalUpper=stack.GetValue("UpperFilters"),OriginalLower=stack.GetValue("LowerFilters")};
            Journal.Atomic(Path.Combine(package.Root,"recovery.json"),System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(card));
        }
        SnapshotCard(null);
        // 此标志要求传独占目录。绝不回落到立即安装或强制重启设备。
        if(!DiInstallDriver(IntPtr.Zero,package.DriverDirectory,DeferredOnly,out _))
            throw new Win32Exception(Marshal.GetLastWin32Error(),"Windows 拒绝延后安装");
        string name=package.Published()??throw new InvalidDataException("预存返回成功但发布名待确认，检查待处理安装");
        SnapshotCard(name);
        Console.WriteLine("已复核唯一发布名 "+name);
    }
    static string SystemCommand(string name,params string[] args)=>Run(Path.Combine(Environment.SystemDirectory,name),20,args);
    internal static bool BcdRequested(string text)=>
        Regex.IsMatch(text,@"(?im)^\s*testsigning\s+(yes|是)\s*$");
    internal static void RequireAdmin(){
        using var me=WindowsIdentity.GetCurrent();
        if(!new WindowsPrincipal(me).IsInRole(WindowsBuiltInRole.Administrator))
            throw new UnauthorizedAccessException("需要已授权的管理员进程");
    }
    static void CreateProtectedHome(){
        string home=Journal.Home;
        var parent=Path.GetDirectoryName(home)!;
        Package.Plain(parent);
        if(Path.GetPathRoot(home)!=Path.GetPathRoot(Environment.SystemDirectory) ||
           Directory.Exists(home) || File.Exists(home))throw new IOException("必须使用系统盘全新受保护目录");
        var sec=new DirectorySecurity();
        sec.SetAccessRuleProtection(true,false);
        foreach(var (sid,rights) in new[]{
            ("S-1-5-18",FileSystemRights.FullControl),("S-1-5-32-544",FileSystemRights.FullControl),
            ("S-1-5-32-545",FileSystemRights.ReadAndExecute)}){
            sec.AddAccessRule(new FileSystemAccessRule(new SecurityIdentifier(sid),rights,
                 InheritanceFlags.ContainerInherit|InheritanceFlags.ObjectInherit,PropagationFlags.None,AccessControlType.Allow));
        }
        new DirectoryInfo(home).Create(sec);
        Package.Plain(home);
        Directory.CreateDirectory(Path.Combine(home,"driver"));
    }
    internal static async Task ScheduleAsync(string source,string pin){
        RequireAdmin();
        if(!OperatingSystem.IsWindowsVersionAtLeast(10,0,22621)||!Environment.Is64BitProcess)
            throw new PlatformNotSupportedException();
        var pkg=Package.Read(source,pin);
        var snapshot=await Snapshot.ReadAsync();
        var facts=Facts.From(snapshot,pkg.Pin,false);
        if(!pkg.Trusted() || pkg.End<DateTimeOffset.UtcNow.AddDays(2) || !facts.Valid || snapshot.Release ||
           !pkg.Matches(snapshot.Models) || pkg.Published()!=null || !BcdRequested(SystemCommand("bcdedit.exe","/enum","{current}")))
            throw new InvalidOperationException("证书、签名启动项、目标、分页或服务状态未通过预约检查");
        CreateProtectedHome();
        var store=new Journal(Journal.Home);
        using var gate=store.Enter();
        bool created=false;
        try{
            foreach(var key in pkg.Data.Files.Keys.Append(Package.Envelope))
                File.Copy(Path.Combine(pkg.Root,key),Path.Combine(Journal.Home,key),false);
            var installed=Package.Read(Journal.Home,pin);
            var port=new WindowsPort(store,installed);
            var current=await Snapshot.ReadAsync();
            var again=Facts.From(current,pin,false);
            if(current.Release || !installed.Matches(current.Models) || !again.Valid ||
               again.Identity!=facts.Identity || again.Boot!=facts.Boot || store.Inhibited)
                throw new InvalidDataException("部署期间环境改变");
            var exe=Path.Combine(Journal.Home,"DriveBufferBoot.exe");
            SystemCommand("sc.exe","create",Service,"binPath=","\""+exe+"\" --service","start=","delayed-auto",
                "DisplayName=","DriveBuffer 0.8");
            created=true;
            var result=new Flow(port,new Record()).Schedule(again,true);
            Console.WriteLine(result.Detail);
        }catch{
            try{store.Inhibit();}finally{if(created)SystemCommand("sc.exe","delete",Service);}
            throw;
        }
    }
}
