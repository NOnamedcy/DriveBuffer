using System.Diagnostics;
using System.Security.Principal;
using System.ServiceProcess;
using DriveCheck;

namespace DriveBufferBoot;

internal sealed class Supervisor : ServiceBase {
    readonly Journal store=new(Journal.Home);
    readonly CancellationTokenSource cancel=new();
    volatile bool ending;
    internal Supervisor(){
        ServiceName=WindowsPort.Service;
        AutoLog=false;
        CanStop=true;
        CanShutdown=true;
    }
    protected override void OnStart(string[] args){
        using var me=WindowsIdentity.GetCurrent();
        if(!me.IsSystem || !Program.Installed())throw new UnauthorizedAccessException();
        _=Task.Run(WatchAsync);
    }
    internal static FileStream Acquire(Journal storage,int seconds){
        var start=Stopwatch.StartNew();
        while(true){
            try{return storage.Enter();}
            catch(IOException)when(start.Elapsed.TotalSeconds<seconds){Thread.Sleep(150);}
        }
    }
    internal static Record Disable(Journal store,bool shutdown,string reason){
        if(!shutdown){
            // 磁盘空间不足等原因导致第一次写入失败时，仍应尝试停止当前会话。
            try{store.Inhibit();}catch(IOException){}catch(UnauthorizedAccessException){}
        }
        using var gate=Acquire(store,shutdown?3:44);
        var record=store.Load();
        if(record.Phase is Phase.Stopped or Phase.Blocked && record.Session=="" && store.Inhibited)return record;
        if(shutdown && record.Phase==Phase.Pending && !store.Inhibited)return record;
        var package=Package.Read(Journal.Home,record.Package);
        return new Flow(new WindowsPort(store,package),record).Halt(shutdown,reason);
    }
    async Task WatchAsync(){
        try{
            if(store.Inhibited)return;
            var first=store.Load();
            if(first.Phase!=Phase.Pending){
                Disable(store,false,"上次未正常退出，自动启动被禁止");
                return;
            }
            var pkg=Package.Read(Journal.Home,first.Package);
            var port=new WindowsPort(store,pkg);
            var wait=Stopwatch.StartNew();
            Facts? facts=null;
            while(wait.Elapsed.TotalSeconds<100){
                cancel.Token.ThrowIfCancellationRequested();
                if(store.Inhibited)return;
                try{
                    var s=await Snapshot.ReadAsync();
                    var f=Facts.From(s,pkg.Pin,pkg.RunningDriver(s.DriverPath) && pkg.Published()!=null);
                    if(!pkg.Matches(s.Models)||!pkg.Trusted())f=f with {Valid=false,Problem="型号或证书信任未通过"};
                    facts=f;
                    if(f.Boot>0 && f.Boot<=first.Boot)return;
                    if(f.Valid && f.Driver)break;
                }catch(Exception ex)when(ex is IOException or System.TimeoutException or OperationCanceledException){
                    facts=null;
                }
                await Task.Delay(4000,cancel.Token);
            }
            using(var gate=Acquire(store,2)){
                if(ending || store.Inhibited)return;
                var state=store.Load();
                if(state!=first)throw new InvalidOperationException();
                Package.Read(pkg.Root,first.Package);
                var flow=new Flow(port,state);
                var current=flow.Start(facts??new Facts(0,"",pkg.Pin,false,false,false,"存储探测超时"));
                if(current.Phase!=Phase.Active)return;
            }
            var trial=Stopwatch.StartNew();
            while(!ending){
                await Task.Delay(8000,cancel.Token);
                using var gate=Acquire(store,2);
                if(ending)return;
                var state=store.Load();
                if(state.Phase!=Phase.Active)return;
                var flow=new Flow(port,state);
                if(trial.Elapsed>=TimeSpan.FromMinutes(15)){
                    flow.Halt(false,"首轮试运行达到 15 分钟，待人工验收");
                    return;
                }
                if(flow.Tick().Phase!=Phase.Active)return;
            }
        }catch(OperationCanceledException)when(ending){}
        catch{
            if(!ending){
                try{Disable(store,false,"控制器异常，停止自动启用");}
                catch{try{store.Inhibit();}catch{}}
            }
        }
    }
    void Finish(bool shutdown){
        ending=true;
        cancel.Cancel();
        try{Disable(store,shutdown,shutdown?"正常关机":"已停止监控服务");}
        catch{try{store.Inhibit();}catch{}}
    }
    protected override void OnShutdown()=>Finish(true);
    protected override void OnStop()=>Finish(false);
}

internal static class Program {
    internal static bool Installed()=>string.Equals(Path.TrimEndingDirectorySeparator(AppContext.BaseDirectory),
        Journal.Home,StringComparison.OrdinalIgnoreCase);
    static async Task<int> Main(string[] args) {
        try{
            if(args is ["--service"] && Installed()){
                ServiceBase.Run(new Supervisor());
                return 0;
            }
            if(args is ["--stop"] && Installed()){
                WindowsPort.RequireAdmin();
                var state=Supervisor.Disable(new Journal(Journal.Home),false,"用户已停用，不随重启自动启用");
                Console.WriteLine(state.Detail);
                return state.Phase is Phase.Stopped or Phase.Blocked && state.Session==""?0:3;
            }
            if(args is ["--schedule",string dir,string pin,"--recovery-verified","--experimental-approved"]){
                await WindowsPort.ScheduleAsync(dir,pin);
                return 0;
            }
            if(args is ["--verify",string folder]){
                var pkg=Package.Read(folder);
                var actual=await Snapshot.ReadAsync();
                var facts=Facts.From(actual,pkg.Pin,false);
                bool model=pkg.Matches(actual.Models);
                Console.WriteLine($"清单已核对 {pkg.Data.Files.Count} 项，签名有效。清单 SHA256 {pkg.Pin}");
                Console.WriteLine($"双盘型号一致 {model}，布局与分页通过 {facts.Valid}，本机信任 {pkg.Trusted()}，测试策略 {facts.Policy}。");
                Console.WriteLine($"只读核验结束。未调用部署、绑定或启用接口。{facts.Problem}");
                return model&&facts.Valid?0:4;
            }
            Console.WriteLine("盘缓 0.8 开发验证工具。--verify <包目录> 仅校验，不安装。");
            return args.Length==0?0:1;
        }catch(Exception ex){
            Console.Error.WriteLine("操作未完成，请检查停用和设备状态。"+ex.Message);
            return 2;
        }
    }
}
