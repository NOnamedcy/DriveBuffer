using System.IO;
namespace DriveBufferBoot;

// 只保存内存状态。不会引用 Windows 安装接口或向驱动发送请求。
internal sealed class Replay : IPort {
    public bool Inhibited {get;private set;}
    internal List<string> Actions {get;}=[];
    internal bool Ready=true,Alive=true,CanStop=true,CanStage=true,Interrupt=false,FailSave=false;
    internal Record Latest=new();
    internal string Session="";
    public void Inhibit(){Inhibited=true;Actions.Add("停用标记");}
    public void Save(Record state){
        if(FailSave && state.Phase==Phase.Active)throw new IOException("模拟写入失败");
        Latest=state;
        Actions.Add("记录 "+state.Phase);
    }
    public void StageOnly(){
        Actions.Add("延后安装");
        if(!CanStage)throw new IOException("模拟预存失败");
    }
    public bool CheckAndStart(string session){
        if(Latest.Phase!=Phase.Checking||session!=Latest.Session)throw new InvalidOperationException();
        Session=session;
        Actions.Add("双盘自检");
        if(Interrupt)Inhibit();
        return Ready;
    }
    public Counts? Pulse(string session){
        Actions.Add("读回双盘");
        return Alive && session==Session?new Counts(2,2):null;
    }
    public bool Stop(string session){
        Actions.Add("双盘停用");
        return CanStop && Session==session;
    }
    internal static Facts Input=>new(1,new string('F',64),new string('B',64),true,true,false,"");
    internal static Facts After=>Input with{Boot=2,Driver=true};
    internal static string Run(int scenario){
        var replay=new Replay{Ready=scenario!=1,CanStop=scenario!=4};
        var flow=new Flow(replay,new Record());
        flow.Schedule(Input,true);
        if(flow.Start(Input).Phase!=Phase.Pending)throw new InvalidOperationException();
        var result=flow.Start(scenario==2?After with{Identity=new string('E',64)}:After);
        if(scenario==1 || scenario==2){
            if((scenario==1 && result.Phase!=Phase.Stopped) || (scenario==2 && result.Phase!=Phase.Blocked) ||
                !replay.Inhibited || replay.Actions.Contains("读回双盘"))throw new InvalidOperationException();
            return scenario==1?"单侧自检失败，已撤销双盘准备，禁止自动重试。":"设备身份变化，已在分配缓存前停止。";
        }
        if(result.Phase!=Phase.Active)throw new InvalidOperationException();
        replay.Alive=scenario!=3;
        result=scenario==3?flow.Tick():flow.Halt(false,"手动停用");
        if(!replay.Inhibited||result.Phase!=(scenario==4?Phase.Unconfirmed:Phase.Stopped))
            throw new InvalidOperationException();
        return scenario switch{
            3=>"服务未取得双盘确认，已停止缓存并阻止下次自动启用。",
            4=>"无法确认两侧均已释放，保留停用标记，提示人工核对。",
            _=>"已模拟重启、双盘自检、启用和一键停用。重启前未提前启动。"
        };
    }
}
