using DriveBufferBoot;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Threading;

namespace DriveCheck;
internal sealed record BootStatus(string Title,string Body,bool Installed,bool CanStop);
public partial class BootWindow : Window {
    readonly DispatcherTimer timer=new(){Interval=TimeSpan.FromSeconds(3)};
    static string Host=>Path.Combine(Journal.Home,"DriveBufferBoot.exe");
    bool waiting;
    public BootWindow(){
        InitializeComponent();
        UpdateState();
        timer.Tick+=(_,_)=>UpdateState();
        Loaded+=(_,_)=>timer.Start();
        Closed+=(_,_)=>timer.Stop();
        Scenario.SelectionChanged+=(_,_)=>Outcome.Text="请选择场景并运行演练。不会操作实际驱动。";
    }
    static bool NormalFile(string path)=>(File.GetAttributes(path)&FileAttributes.ReparsePoint)==0;
    internal static BootStatus ReadState(){
        if(!Directory.Exists(Journal.Home))return new("尚未预约启动",
            "未安装盘缓启动控制器。下次重启不会自动加速，G 盘没有为盘缓预留空间。安装后才能使用一键停用。",false,false);
        bool canStop=false;
        try{
            if(!NormalFile(Journal.Home) || !File.Exists(Host) || !NormalFile(Host))throw new InvalidDataException();
            canStop=true;
            var store=new Journal(Journal.Home);
            return Describe(store.Load(),store.Inhibited,DateTimeOffset.UtcNow.ToUnixTimeSeconds());
        }catch{
            return new("状态未确认","控制器文件或启动记录无法核对，请先停用并查阅恢复卡。",true,canStop);
        }
    }
    internal static BootStatus Describe(Record s,bool inhibited,long now){
        if(s.Phase==Phase.Unconfirmed || inhibited && s.Phase is not (Phase.Blocked or Phase.Stopped))
            return new("已要求停用，释放待确认","已阻止自动启用。请核对两盘状态，勿自行删除驱动或关闭测试签名。",true,true);
        if(s.Phase==Phase.Active){
            if(now-s.At is <0 or >=24 || s.Session.Length!=16)
                return new("运行状态待确认","近期没有收到有效的双盘确认记录。可手动请求停用。",true,true);
            return new("双盘读缓存已启用",$"控制器最近确认两盘在线。D 盘命中 {s.DHits:N0} 次，F 盘命中 {s.FHits:N0} 次。记录距今 {now-s.At} 秒。",true,true);
        }
        var title=s.Phase switch{
            Phase.Pending=>"等待完整重启",
            Phase.Staging=>"正在准备延后安装",
            Phase.Checking=>"正在自检，尚未启用",
            Phase.Stopping=>"正在停用",
            Phase.Stopped=>"已停用",
            Phase.Blocked=>"自动启用已阻止",
            _=>"状态未确认"
        };
        return new(title,s.Detail,true,s.Phase is not (Phase.Stopped or Phase.Blocked));
    }
    void UpdateState(){
        var status=ReadState();
        Heading.Text=status.Title;
        Detail.Text=status.Body;
        Halt.IsEnabled=!waiting && status.CanStop;
    }
    internal void Play(){
        try{Outcome.Text="模拟结果   "+Replay.Run(Scenario.SelectedIndex);}
        catch{Outcome.Text="模拟流程未通过，请核对验证记录。";}
    }
    void Play_Click(object sender,RoutedEventArgs e)=>Play();
    void Back_Click(object sender,RoutedEventArgs e)=>Close();
    async void Halt_Click(object sender,RoutedEventArgs e){
        if(waiting || !ReadState().CanStop)return;
        waiting=true;
        UpdateState();
        Notice.Visibility=Visibility.Visible;
        Notice.Text="正在申请管理员权限并核对停用结果…";
        try{
            using var child=Process.Start(new ProcessStartInfo(Host,"--stop"){
                UseShellExecute=true,Verb="runas",WorkingDirectory=Journal.Home,WindowStyle=ProcessWindowStyle.Hidden
            })??throw new IOException();
            using var cancel=new CancellationTokenSource(TimeSpan.FromSeconds(65));
            await child.WaitForExitAsync(cancel.Token);
            Notice.Text=child.ExitCode==0?"自动启用已阻止。此操作不会卸载设备筛选器。":
                "未确认两盘均已停用，请参照恢复卡核对。";
        }catch{Notice.Text="请求被取消、失败或超时，尚不能确认是否已停用。";}
        finally{waiting=false;UpdateState();}
    }
}
