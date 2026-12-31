using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using DriveCheck;

namespace DriveBufferBoot;

[JsonConverter(typeof(JsonStringEnumConverter<Phase>))]
internal enum Phase { Fresh, Staging, Pending, Checking, Active, Stopping, Stopped, Blocked, Unconfirmed }

internal sealed record Record(Phase Phase=Phase.Fresh,long Boot=0,string Identity="",string Package="",
    string Session="",string Detail="",ulong DHits=0,ulong FHits=0,long At=0);
internal readonly record struct Counts(ulong D,ulong F);
internal sealed record Facts(long Boot,string Identity,string Package,bool Valid,bool Policy,bool Driver,string Problem)
{
    internal static Facts From(Snapshot snapshot,string package,bool driverVerified){
        var identity=Fingerprint(snapshot);
        string? issue=Plan.Fixed.CheckLayout(snapshot);
        if(snapshot.ModelCount!=2 || identity.Length==0)issue??="设备或分区身份不完整";
        if(snapshot.Boot<=0 || snapshot.Integrity is null)issue??="无法读取本次启动标识或内核策略";
        if(snapshot.Find("G") is not {MinimumMiB:>0,PageMiB:>0})issue??="未确认 G 盘原分页文件";
        if(snapshot.Lab)issue??="存在实验驱动";
        return new(snapshot.Boot,identity,package,issue==null,
            snapshot.Integrity is uint flags && (flags&3)==3,driverVerified,issue??"");
    }
    internal static string Fingerprint(Snapshot snapshot){
        var fields=new List<object>();
        foreach(string letter in new[]{"D","F","G"}){
            var v=snapshot.Find(letter);
            if(v==null || string.IsNullOrWhiteSpace(v.MediumId)||string.IsNullOrWhiteSpace(v.VolumeId))return "";
            // 盘号可以随重启变化，设备与卷身份、分区边界、盘符和分页方案不能漂移。
            fields.Add(new{letter,v.MediumId,v.VolumeId,v.Start,v.Length,v.Kind,v.Bus,v.Sector,
                v.PhysicalSector,v.MinimumMiB,v.MaximumMiB});
        }
        return Convert.ToHexString(SHA256.HashData(JsonSerializer.SerializeToUtf8Bytes(fields)));
    }
}
internal interface IPort {
    bool Inhibited {get;}
    void Inhibit();
    void Save(Record state);
    void StageOnly();
    bool CheckAndStart(string session);
    Counts? Pulse(string session);
    bool Stop(string session);
}

// 该流程同时用于实际系统适配器与隔离回放。所有系统副作用集中在 IPort。
internal sealed class Flow(IPort port,Record initial) {
    internal Record State {get;private set;}=initial;
    void Commit(Record next) {
        port.Save(next);
        State=next;
    }
    Record Set(Phase phase,string message) {
        Commit(State with{Phase=phase,Detail=message});
        return State;
    }
    internal Record Schedule(Facts f,bool prerequisites){
        if(State.Phase!=Phase.Fresh || port.Inhibited || !prerequisites || !f.Valid || f.Driver ||
           f.Boot<=0 || f.Package.Length!=64 || f.Identity.Length!=64)
            throw new InvalidOperationException("尚未满足预约条件或已经有安装事务");
        Commit(new Record(Phase.Staging,f.Boot,f.Identity,f.Package,Detail:"预存前已写入事务记录"));
        try{
            port.StageOnly();
            if(port.Inhibited)throw new InvalidOperationException("已要求停止");
            return Set(Phase.Pending,"等待下次完整重启，尚未确认设备绑定");
        }catch{
            port.Inhibit();
            Set(Phase.Blocked,"预存结果需核实，禁止自动重试和在线补装");
            throw;
        }
    }
    static string NewSession(){
        string value;
        do { value=Convert.ToHexString(RandomNumberGenerator.GetBytes(8)); } while(value=="0000000000000000");
        return value;
    }
    internal Record Start(Facts f){
        if(port.Inhibited)return Halt(false,"已设置持久停用标记");
        if(State.Phase!=Phase.Pending){
            if(State.Phase is Phase.Checking or Phase.Active or Phase.Stopping or Phase.Unconfirmed)
                return Halt(false,"上次退出未确认，不自动重试");
            return Set(Phase.Blocked,"没有可用的启动预约");
        }
        if(f.Boot>0 && f.Boot<=State.Boot)return State;
        if(!f.Valid || f.Boot<=0 || f.Identity!=State.Identity || f.Package!=State.Package || !f.Driver || !f.Policy){
            port.Inhibit();
            var reason=!f.Valid?f.Problem:f.Identity!=State.Identity?"磁盘或分页方案变化":
                f.Package!=State.Package?"包摘要不符":!f.Policy?"测试签名策略未生效":"两盘驱动加载未确认";
            return Set(Phase.Blocked,reason);
        }
        Commit(State with{Phase=Phase.Checking,Boot=f.Boot,Session=NewSession(),DHits=0,FHits=0,
            Detail="正在检查两侧绑定，只有双盘样本通过才允许启用"});
        try{
            if(port.Inhibited || !port.CheckAndStart(State.Session) || port.Inhibited)
                return Halt(false,"双盘自检没有通过或已请求停用");
            // 启动命令返回成功后，再独立读回两盘的就绪标记、会话、故障码及命中数。
            return Tick();
        }catch{
            return Halt(false,"自检异常或写入启动记录失败");
        }
    }
    internal Record Tick(){
        if(State.Phase is not (Phase.Active or Phase.Checking))return State;
        Counts? counts=null;
        try{if(!port.Inhibited)counts=port.Pulse(State.Session);}catch{counts=null;}
        if(!counts.HasValue || port.Inhibited)return Halt(false,"双盘状态未确认或收到停用请求");
        Commit(State with{Phase=Phase.Active,DHits=counts.Value.D,FHits=counts.Value.F,Detail="双盘自检及运行状态确认通过"});
        return State;
    }
    internal Record Halt(bool shutdown,string reason) {
        bool next=shutdown && State.Phase==Phase.Active && !port.Inhibited;
        bool canRecord=true;
        try{
            if(!next)port.Inhibit();
            Set(Phase.Stopping,reason);
        }catch{ canRecord=false;next=false; }
        bool stopped=false;
        try{stopped=State.Session.Length==0 || port.Stop(State.Session);}catch{stopped=false;}
        if(!stopped || !canRecord || !next || port.Inhibited) {
            port.Inhibit();
            if(!stopped || !canRecord)return Set(Phase.Unconfirmed,"已禁止自动启动，资源回收待核对");
            Commit(State with{Phase=Phase.Stopped,Session="",Detail=reason});
        }else{
            Commit(State with{Phase=Phase.Pending,Session="",Detail="正常关机已停止，下一次启动重新自检"});
        }
        return State;
    }
}
