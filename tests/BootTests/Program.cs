using DriveCheck;
using DriveBufferBoot;
using static DriveBufferBoot.Replay;

static class BootTests {
    static int tests;
    static void Check(bool ok,string name){
        if(!ok)throw new Exception(name);
        tests++;
    }
    static void Deny(Action action,string name){
        try{action();}catch{Check(true,name);return;}
        throw new Exception("未拒绝 "+name);
    }
    static Flow Pending(Replay port){
        var flow=new Flow(port,new Record());
        flow.Schedule(Input,true);
        return flow;
    }
    static void TransitionTests(){
        for(int scenario=0;scenario<=4;scenario++){
            var message=Replay.Run(scenario);
            Check(message.Length>0,"界面回放");
            Console.WriteLine($"隔离回放 {scenario+1}  {message}");
        }
        var p=new Replay();
        var f=Pending(p);
        Check(p.Actions.SequenceEqual(["记录 Staging","延后安装","记录 Pending"]),"先记录后预约");
        Check(f.Start(Input).Phase==Phase.Pending && p.Session=="","同次开机禁止提前启用");
        Deny(()=>f.Schedule(Input,true),"重复预约");
        Check(f.Start(After).Phase==Phase.Active && p.Session.Length==16,"下一次启动自检");
        var first=p.Session;
        Check(f.Tick().DHits==2 && f.State.FHits==2,"双盘计数");
        Check(f.Halt(true,"关机").Phase==Phase.Pending && !p.Inhibited && f.State.Session=="","正常关机");
        Check(f.Start(After).Phase==Phase.Pending,"关机后不能本次复用");
        Check(f.Start(After with{Boot=3}).Phase==Phase.Active && p.Session!=first,"下次重做自检");
        Check(f.Halt(false,"手动").Phase==Phase.Stopped && p.Inhibited &&
            p.Actions.IndexOf("停用标记")<p.Actions.LastIndexOf("双盘停用"),"持久禁止优先");
        Check(f.Start(After with{Boot=4}).Phase!=Phase.Active,"停用防复活");
        foreach(var bad in new[]{Input with{Driver=true},Input with{Valid=false},Input with{Identity=""},
            Input with{Boot=0},Input with{Package=""}}){
            var port=new Replay();
            Deny(()=>new Flow(port,new Record()).Schedule(bad,true),"预存条件不全");
            Check(port.Actions.Count==0,"提前拒绝无副作用");
        }
        Deny(()=>new Flow(new Replay(),new Record()).Schedule(Input,false),"恢复条件未核实");
        var failed=new Replay{CanStage=false};
        Deny(()=>Pending(failed),"预存报错");
        Check(failed.Inhibited && failed.Latest.Phase==Phase.Blocked &&
            failed.Actions.Count(a=>a=="延后安装")==1,"失败后不自动补装");
        foreach(var bad in new[]{After with{Driver=false},After with{Policy=false},After with{Boot=0},
             After with{Identity=""},After with{Package="不匹配"},After with{Valid=false,Problem="变更"}}){
            var port=new Replay();
            Check(Pending(port).Start(bad).Phase==Phase.Blocked && port.Inhibited && port.Session=="","开机校验拒绝");
        }
        foreach(var port in new[]{new Replay{Interrupt=true},new Replay{FailSave=true},new Replay{Alive=false}}){
            var flow=Pending(port);
            Check(flow.Start(After).Phase==Phase.Stopped && port.Inhibited &&
               port.Actions.Contains("双盘停用"),"中断、失联、落盘失败回退");
        }
        var crash=new Replay();
        var running=Pending(crash).Start(After);
        Check(new Flow(crash,running).Start(After with{Boot=3}).Phase==Phase.Stopped &&
            crash.Inhibited && crash.Actions.Count(a=>a=="双盘自检")==1,"异常退出禁止重试");
        var stop=new Replay{CanStop=false};
        var lost=Pending(stop);
        lost.Start(After);
        Check(lost.Halt(true,"关机").Phase==Phase.Unconfirmed && stop.Inhibited,"回收异常不续约");
        Check(WindowsPort.DeferredOnly==0x40,"延后标志");
        Check(WindowsPort.BcdRequested("testsigning     Yes\r\n") && WindowsPort.BcdRequested("testsigning    是\r\n")
             && !WindowsPort.BcdRequested("testsigning No") && !WindowsPort.BcdRequested("setup Yes"),"仅读当前启动项");
        Check(WindowsPort.ParsePulse("123 456")==new Counts(123,456),"读回格式");
        foreach(var text in new[]{"0","1 2 3","1  2","18446744073709551616 1","-1 0","0 2\n0 0"})
            Check(WindowsPort.ParsePulse(text)==null,"异常计数");
    }
    static void IdentityTests(){
        Volume Disk(string letter,int disk,bool cache=false)=>new(letter,disk,"介质",cache?"SSD":"HDD",cache?"NVMe":"SATA",
            "NTFS",true,true,true,true,false,0,1L<<20,1L<<39,512,4096,true,100L<<30,cache?40960:0,
            cache?40960:0,cache?61440:0,"设备"+letter,"卷"+letter);
        var d=Disk("D",1);
        var f=Disk("F",2);
        var g=Disk("G",3,true);
        var source=new Snapshot([d,f,g],false,false,"开机",true,2,3,123);
        var facts=Facts.From(source,Input.Package,true);
        Check(facts.Valid && facts.Policy && facts.Identity.Length==64,"设备签名");
        Check(Facts.Fingerprint(source with{Volumes=[f,g,d with{Disk=6,Free=90L<<30}]})==facts.Identity,"重新编号与容量变化");
        foreach(var different in new[]{d with{VolumeId="卷X"},d with{MediumId="设备X"},d with{Start=4096},
            d with{Length=1L<<38},d with{Sector=4096}})
            Check(Facts.Fingerprint(source with{Volumes=[different,f,g]})!=facts.Identity,"身份漂移");
        Check(Facts.Fingerprint(source with{Volumes=[d,f,g with{MaximumMiB=40960}]})!=facts.Identity,"分页漂移");
        foreach(var invalid in new[]{source with{KnownPaging=false},source with{Volumes=[d,f,g with{PageMiB=0,MinimumMiB=0,MaximumMiB=0}]},
          source with{ModelCount=0},source with{Volumes=[d,f,g with{Free=88L<<30}]},source with{Lab=true},
          source with{Volumes=[d with{MediumId=""},f,g]}})
            Check(!Facts.From(invalid,Input.Package,true).Valid,"条件缺失需阻止");
    }
    static void JournalTests(){
        string root=Path.Combine(Path.GetTempPath(),"盘缓启动记录-"+Guid.NewGuid().ToString("N"));
        if(!root.StartsWith(@"D:\CodexData\",StringComparison.OrdinalIgnoreCase))throw new InvalidOperationException();
        Directory.CreateDirectory(root);
        var j=new Journal(root);
        var one=Path.Combine(root,"oem41.inf");
        var two=Path.Combine(root,"oem42.inf");
        File.WriteAllText(one,"模拟扩展");
        var length=new FileInfo(one).Length;
        var hash=Package.Digest(one);
        Check(Package.FindPublished(root,length,hash)=="oem41.inf","唯一发布名");
        Check(Package.FindPublished(root,length,new string('C',64))==null,"不同摘要不能误认");
        File.Copy(one,two);
        Deny(()=>Package.FindPublished(root,length,hash),"重复发布名");
        File.Delete(one);
        File.Delete(two);
        using(var guard=j.Enter()){
            Deny(()=>j.Enter().Dispose(),"禁止两个控制器同时操作");
            j.Save(new Record(Phase.Checking,Session:"A000000000000001"));
            Check(j.Load().Phase==Phase.Checking,"中断可识别");
            j.Save(new Record(Phase.Pending));
            j.Inhibit();j.Inhibit();
            Check(j.Load().At>0 && j.Inhibited,"持久停用与幂等");
            j.Save(new Record(Phase.Active));
            Deny(()=>j.Load(),"活跃状态丢失会话");
            j.Save(new Record(Phase.Pending,Session:"A000000000000001"));
            Deny(()=>j.Load(),"等待期间不允许遗留会话");
            j.Save(new Record(Phase.Checking,Session:"0000000000000000"));
            Deny(()=>j.Load(),"禁止全零会话");
            File.WriteAllText(j.StatePath,"{");
            Deny(()=>j.Load(),"损坏的记录");
        }
        foreach(var file in new[]{j.StatePath,j.StopPath,Path.Combine(root,"control.lock")})File.Delete(file);
        Directory.Delete(root);
    }
    static void Main(){
        TransitionTests();
        IdentityTests();
        JournalTests();
        Console.WriteLine($"盘缓 0.8 启动、心跳、故障与停用共 {tests} 项断言通过。使用内存适配器和独立文件。");
    }
}
