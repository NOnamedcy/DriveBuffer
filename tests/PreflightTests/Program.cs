using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using DriveCheck;

internal static class Program
{
    static void Require(bool test,string message){
        if(!test)throw new Exception("未通过：" + message);
    }
    static void Simulate(){
        var p=new Plan(32,16);
        var d=new Volume("D",1,"HDD","HDD","SATA","NTFS",true,true,true,true,false,0,8L<<20,2L<<40,512,4096,true,200L<<30,0);
        var f=d with {Letter="F",Disk=2,Start=256L<<20,Length=(900L<<30)+3*512,Extras=2};
        var g=d with {Letter="G",Disk=3,Kind="SSD",Bus="NVMe",Free=p.Need};
        Snapshot Setup(params Volume[] list)=>new(list,false,false,"10:00:00");
        var data=Setup(d,f,g);
        Require(p.CheckLayout(data)==null && p.IndexMiB==192,"容量精确边界与不满页的分区尾部");
        Require(p.Blockers(data).Length>=2,"容量通过也不可启动");
        Require(p.Blockers(data with {Lab=true,Release=true}).Length>=2,"拒绝依赖同名驱动服务");
        var shared=g with{PageMiB=40960,MinimumMiB=40960,MaximumMiB=61440,Free=p.Need+20*Plan.GiB};
        Require(p.CheckLayout(Setup(d,f,shared))==null && p.NeedFor(shared)==(88L<<30)+(128L<<20),"允许共用有上限的分页盘");
        foreach(var bad in new[]{shared with{Free=shared.Free-1},shared with{MaximumMiB=0},shared with{MinimumMiB=0},
            shared with{PageMiB=65536},shared with{MaximumMiB=long.MaxValue}})
            Require(p.CheckLayout(Setup(d,f,bad))!=null,"分页增长余量或配置无效");
        Require(p.CheckLayout(Setup(d,f,shared) with{KnownPaging=false})!=null,"拒绝未确定的分页方案");
        Require(p.CheckLayout(Setup(d,g))!=null && p.CheckLayout(Setup(d,d,f,g))!=null,"缺盘、重复盘符");
        foreach(var bad in new[]{f with{Disk=1},f with{PageMiB=128},f with{System=true},f with{Fixed=false},
            f with{Healthy=false},f with{Writable=false},f with{Format="FAT32"},f with{Start=0},f with{Length=long.MaxValue},
            f with{Bus="USB"},f with{Kind="SSD"},f with{Online=false},f with{PhysicalSector=8192},f with{DataPartition=false}})
            Require(p.CheckLayout(Setup(d,bad,g))!=null,"阻止不符合要求的目标");
        foreach(var bad in new[]{g with{Free=p.Need-1},g with{Disk=2},g with{Bus="SATA"},g with{Kind="HDD"}})
            Require(p.CheckLayout(Setup(d,f,bad))!=null,"阻止不符合要求的缓存盘");
        Require(new Plan(64,64).CheckLayout(data)!=null,"总容量上限");
        Require(Plan.Fixed==p && new Plan(16,32).CheckLayout(data)!=null,"固定 32 加 16 GiB 配额");
        Console.WriteLine("通过双盘规划、容量临界值、异常映射、同名服务、分页文件和启动闭锁测试。");
    }
    static void Render(FrameworkElement surface,int width,string output)
    {
        surface.Measure(new Size(width,double.PositiveInfinity));
        int height=(int)Math.Ceiling(surface.DesiredSize.Height);
        surface.Arrange(new Rect(0,0,width,height));surface.UpdateLayout();
        var bmp=new RenderTargetBitmap(width,height,96,96,PixelFormats.Pbgra32);
        bmp.Render(surface);
        var encoder=new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var f=File.Create(output);
        encoder.Save(f);
        Console.WriteLine($"已核对检查窗口渲染 {width} × {height}");
    }
    [STAThread]
    static int Main(string[] args){
        try{
            Simulate();
            if(args.Length==0)return 0;
            if((args.Length!=1 && !(args.Length==2 && args[1]=="--pair")) || !Path.GetFullPath(args[0]).StartsWith(@"D:\CodexData\",StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException();
            // 启动任何 WPF 消息循环前完成只读设备查询。窗口仅离屏渲染。
            var snapshot=Snapshot.ReadAsync().GetAwaiter().GetResult();
            var plan=new Plan(32,16);
            foreach(var v in snapshot.Volumes)Console.WriteLine($"{v.Letter} #{v.Disk} {v.Kind} {v.Bus} 分区 {v.Start} + {v.Length} 可用 {v.Free} 分页 {v.PageMiB} MiB");
            Console.WriteLine($"设备匹配 {snapshot.ModelCount}  内核标志 {snapshot.Integrity:X}  {snapshot.TrustDescription}");
            Console.WriteLine("系统检查："+(plan.CheckLayout(snapshot)??"布局通过"));
            foreach(var message in plan.Blockers(snapshot))Console.WriteLine(message);
            Require(snapshot.Volumes.Length>0,"无有效设备");
            PairReport? last=null;
            if(args.Length==2){
                Require(plan.CheckLayout(snapshot)==null,"双盘测试设备不符");
                Require(snapshot.ModelCount==2 && snapshot.Integrity!=null,"当前设备和内核信任选项可读");
                for(int pass=1;pass<=2;pass++){
                    last=PairReport.RunAsync(snapshot,CancellationToken.None).GetAwaiter().GetResult();
                    var options=new System.Text.Json.JsonSerializerOptions{PropertyNamingPolicy=System.Text.Json.JsonNamingPolicy.CamelCase};
                    string json=string.Join("\n",last.Rows.Select(x=>System.Text.Json.JsonSerializer.Serialize(x,options)));
                    File.WriteAllText(Path.Combine(args[0],$"verify-pair-{pass}.jsonl"),json+"\n");
                    foreach(var drive in new[]{"D","F"})
                        Console.WriteLine($"复测 {pass} {drive} 并发直读 {last.Find(drive,"directMix").MeanMs:F3} ms  缓存 {last.Find(drive,"warmMix").MeanMs:F3} ms");
                    Require(last.Rows.Last().PageGrowthMiB==(Plan.Growth(snapshot.Find("G")!)>>20),"核验内存增长余量");
                    foreach(string bad in new[]{json.Replace("\"pageGrowthMiB\":"+last.Rows.Last().PageGrowthMiB,"\"pageGrowthMiB\":-1"),
                        json.Replace("\"cleanup\":true","\"cleanup\":false"),
                        json.Replace("\"hits\":160","\"hits\":159"),json.Replace("\"corruptDetected\":1","\"corruptDetected\":0"),
                        json.Replace("\"probeHits\":4","\"probeHits\":3"),
                        json.Replace("\"probeFiles\":2","\"probeFiles\":1"),
                        json.Replace("\"scanSkipped\":98","\"scanSkipped\":99"),
                        json.Replace("\"scanSavedBytes\":983040","\"scanSavedBytes\":0"),
                        json.Replace("\"bypass\":160","\"bypass\":159"),
                        json.Replace("\"bytesCompared\":82051072","\"bytesCompared\":0")}){
                        bool rejected=false;
                        try{PairReport.Parse(bad,snapshot);}catch(InvalidDataException){rejected=true;}
                        Require(rejected,"必须拒绝不完整的样本记录");
                    }
                }
            }
            var app=new Application{ShutdownMode=ShutdownMode.OnExplicitShutdown};
            var window=new MainWindow();
            window.ShowReport(snapshot,null);
            foreach(int width in new[]{950,810})Render(window.Surface,width,Path.Combine(args[0],$"check-{width}.png"));
            Require(window.Messages.Children.Count==plan.Blockers(snapshot).Length,"阻断提示");
            Require(window.CapacityNote.Text.Contains("192") && window.DLabel.Text.Contains("32") &&
                window.FLabel.Text.Contains("16"),"双盘固定容量显示");
            window.ShowReport(null,"未识别");
            Require(window.LeftLabel.Text.Contains("待确认")&&window.Messages.Children.Count==1,"查询失败清除旧结果");
            if(last!=null) {
                var result=new PairWindow(snapshot);
                result.Display(last);
                Require(result.FirstReads.Text.Contains("320 / 320") && result.Skipped.Text.Contains("196 / 256")
                    && result.ScanTraffic.Text.Contains(1.875.ToString("0.###")),"核对双盘策略统计");
                Render(result.Surface,787,Path.Combine(args[0],"pair-verified.png"));
                result.Close();
            }
            var boot=new BootWindow();
            Require(!boot.Halt.IsEnabled && boot.Heading.Text.Contains("尚未预约"),"未部署时停用按钮禁用");
            for(int i=4;i>=0;i--){
                boot.Scenario.SelectedIndex=i;
                boot.Play();
                Require(boot.Outcome.Text.StartsWith("模拟结果"),"演练结果明确标记模拟");
            }
            var state=new DriveBufferBoot.Record(DriveBufferBoot.Phase.Active,Session:"1234567890ABCDEF",At:100);
            Require(BootWindow.Describe(state,false,101).Title.Contains("已启用") &&
                !BootWindow.Describe(state,false,124).Title.Contains("已启用") &&
                !BootWindow.Describe(state,true,101).Title.Contains("已启用"),"过期和停用不显示活跃");
            Render(boot.Surface,707,Path.Combine(args[0],"boot-08.png"));
            boot.Close();
            window.Close();app.Shutdown();
            return 0;
        } catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
    }
}
