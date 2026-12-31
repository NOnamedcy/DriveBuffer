using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace DriveBuffer;
public partial class MainWindow: Window
{
    readonly DispatcherTimer tick=new(){Interval=TimeSpan.FromSeconds(1)};
    readonly List<Sample> samples=[];
    readonly Dictionary<string,Reading> records=[];
    readonly TextBlock[,] fields=new TextBlock[4,6];
    Meter? meter;
    CancellationTokenSource? task;
    bool loaded,refreshing,closing;
    Disk? Source=>SourceDisk.SelectedItem as Disk;
    Disk? Cache=>CacheDisk.SelectedItem as Disk;
    int SizeMiB=>(Sizes.SelectedItem as Capacity)?.MiB??16384;
    const string Instructions="每组随机读取 160 次，每次 64 KiB。并发组同时写入 160 次，每次 128 KiB。数值越低，读取等待越短。";
    public MainWindow()
    {
        InitializeComponent();
        string[] captions=["测试场景","直读均值","缓存均值","缓存 P95","命中次数","回源次数"];
        string[] rows=["首次填充","重复读取","同时写入"];
        for(int i=0;i<4;i++)
        for(int j=0;j<6;j++)
        {
            var t=new TextBlock {Text=i==0? captions[j] : j==0 ? rows[i-1]:"—",Margin=new Thickness(10,0,10,0),
                VerticalAlignment=VerticalAlignment.Center, HorizontalAlignment=j==0?HorizontalAlignment.Left:HorizontalAlignment.Right,
                FontSize=i==0?13:14, Foreground=(Brush)FindResource(i==0?"Muted":j==2?"Accent":"Muted"),
                FontWeight=i>0&&j==2?FontWeights.SemiBold:FontWeights.Normal};
            if(i==1&&j==1)t.ToolTip="填充前已读过样本，首轮冷读不可直接对比。";
            if(j==3)t.ToolTip="95% 的读取用时不超过该值";
            if(j==5)t.ToolTip="缓存路径实际发起的机械盘读取次数";
            Grid.SetRow(t,i);Grid.SetColumn(t,j); Results.Children.Add(t);fields[i,j]=t;
        }
        Sizes.ItemsSource=Capacity.Values.Select(i=>new Capacity(i)).ToArray();
        Sizes.SelectedItem=new Capacity(16384);
        loaded=true;
        Note.Text=Instructions;
        tick.Tick+=(_,_)=>Poll();
        Closing+=(_,e)=>{
            if(task!=null){closing=true; e.Cancel=true; task.Cancel();return;}
            tick.Stop();meter?.Dispose();
        };
        Hint.Text="正在检测内置机械盘与固态盘…";
        Refresh.IsEnabled=false;
    }

    internal async Task LoadDevicesAsync()
    {
        if(refreshing||task!=null)return;
        refreshing=true;
        tick.Stop();meter?.Dispose();meter=null;
        Refresh.IsEnabled=false;
        Start.IsEnabled=false;
        try{
            string? old=Source?.Letter,cache=Cache?.Letter;
            var all=await Runner.ListAsync(CancellationToken.None);
            var a=all.Where(x=>x.Kind=="hdd"&&x.Bus!=7).OrderByDescending(x=>x.Letter==(old??"D")).ToArray();
            var b=all.Where(x=>x.Kind=="ssd"&&x.Bus!=7&&x.Letter!="C").OrderByDescending(x=>x.Letter==(cache??"G")).ToArray();
            SourceDisk.ItemsSource=a; CacheDisk.ItemsSource=b;
            SourceDisk.SelectedIndex=a.Length>0?0:-1;
            CacheDisk.SelectedIndex=b.Length>0?0:-1;
            Reset();
            try {meter=new Meter();tick.Start();}
            catch(Exception ex){Health.Text=ex.Message;}
        }
        catch(Exception ex){SourceDisk.ItemsSource=null;CacheDisk.ItemsSource=null;Hint.Text=ex.Message;}
        finally{Refresh.IsEnabled=true;refreshing=false;}
    }
    async void Refresh_Click(object sender,RoutedEventArgs e)=>await LoadDevicesAsync();
    void SourceChanged(object sender,SelectionChangedEventArgs e)
    {
        if(!loaded)return;
        samples.Clear();Draw();
        Busy.Text=ReadRate.Text=WriteRate.Text=Queue.Text="—";
        Health.Text="最近 60 秒  ·  等待采样";
        Reset();
    }
    void CacheChanged(object sender,SelectionChangedEventArgs e){ if(loaded)Reset(); }
    void SizeChangedHandler(object sender,SelectionChangedEventArgs e){ if(loaded)Reset(); }
    void PlotChanged(object sender,SizeChangedEventArgs e){if(loaded)Draw();}
    static string Remaining(Disk? x)=>x==null?"":$"可用 {x.Free/1073741824d:N1} GiB";
    void ClearResults()
    {
        records.Clear();
        for(int i=1;i<=3;i++)for(int j=1;j<=5;j++)fields[i,j].Text="—";
    }
    void Reset()
    {
        ClearResults();
        Note.Text=Instructions;
        ResultState.Text="尚未测试";
        SourceFree.Text=Remaining(Source);CacheFree.Text=Remaining(Cache);
        Footprint.Text=$"索引内存 {SizeMiB/256d:0.###} MiB";
        Start.IsEnabled=false;
        if(Source==null||Cache==null){Hint.Text="需要一块内置机械盘和另一块非 C 盘的内置固态盘。外接盘不参与测试。";return;}
        if(Source.DiskId==Cache.DiskId||Math.Min(Source.Free,Cache.Free)<=(2L<<30)) {
            Hint.Text="请选择不同设备，并确保两盘各有超过 2 GiB 可用空间。";return;
        }
        if(!Capacity.Fits(Cache.Free,SizeMiB)){
            Hint.Text="按此上限使用后，固态盘剩余空间不足 20 GiB。请调低上限，或选 128 MiB 小样本。";return;
        }
        Hint.Text=SizeMiB>128
            ? $"按需分配，满额后 {Cache.Letter} 盘预计剩余 {Cache.Free/1073741824d-SizeMiB/1024d:N1} GiB。测试在 {Source.Letter} 盘生成 136 MiB 样本，{Cache.Letter} 盘实际占用不超过 128 MiB，结束后删除。"
            : $"在 {Source.Letter} 盘新建 {SizeMiB+8} MiB 样本，在 {Cache.Letter} 盘新建 {SizeMiB} MiB 缓存。测试后自动删除，不修改已有文件。";
        Start.IsEnabled=true;
    }
    void Poll()
    {
        if(Source==null)return;
        var point=meter?.Read(Source.DiskId);
        if(point is not Sample s) {
            Health.Text="等待磁盘计数器";
            Busy.Text=ReadRate.Text=WriteRate.Text=Queue.Text="—";
            samples.Clear();Draw();return;
        }
        if(samples.Count==60)samples.RemoveAt(0);
        samples.Add(s);
        ReadRate.Text=s.Read.ToString("N2"); WriteRate.Text=s.Write.ToString("N2");
        Queue.Text=s.Queue.ToString("N0");Busy.Text=s.Busy.ToString("N0")+"%";
        var recent=samples.TakeLast(6).ToArray();
        var label=recent.Average(x=>x.Busy)<10?"负载较低":
            recent.Sum(x=>x.Write)>recent.Sum(x=>x.Read)*1.5?"写入为主":
            recent.Sum(x=>x.Read)>recent.Sum(x=>x.Write)*1.5?"读取为主":"混合读写";
        Health.Text="最近 60 秒  ·  "+(task!=null?"测试中":label);
        Draw();
    }
    void Draw()
    {
        var w=Plot.ActualWidth-8; var h=Plot.ActualHeight-8;
        Trace.Points.Clear();Shade.Points.Clear();Dot.Visibility=Visibility.Hidden;
        if(w<1||h<1||samples.Count==0)return;
        var x=4+w*(60-samples.Count)/59;
        Shade.Points.Add(new Point(x,h+4));
        for(int i=0;i<samples.Count;i++){
            Point p=new(x+i*w/59,4+h*(100-samples[i].Busy)/100);
            Trace.Points.Add(p); Shade.Points.Add(p);
            if(i==samples.Count-1){Canvas.SetLeft(Dot,p.X-3.5);Canvas.SetTop(Dot,p.Y-3.5);Dot.Visibility=Visibility.Visible;}
        }
        Shade.Points.Add(new Point(w+4,h+4));
    }
    void ShowRow(int i,string d,string a)
    {
        if(i>1 && records.TryGetValue(d,out var direct))fields[i,1].Text=$"{direct.MeanMs:F3} ms";
        if(!records.TryGetValue(a,out var r))return;
        fields[i,2].Text=$"{r.MeanMs:F3} ms";fields[i,3].Text=$"{r.P95Ms:F3} ms";
        fields[i,4].Text=$"{r.Hits} / {r.Reads}";fields[i,5].Text=r.SourceReads.ToString();
    }
    void ShowRecord(Reading row)
    {
        records[row.Stage]=row;
        Progress.Value=records.Count;
        ResultState.Text=row.Stage switch{
            "direct"=>"正在填充固态盘缓存","cold"=>"正在测量重复直读","repeat"=>"正在测量缓存读取",
            "warm"=>"正在测量读写争用","directMix"=>"正在测量同时读写","warmMix"=>"正在校验数据与清理文件",_=>"正在核对结果"};
        ShowRow(1,"direct","cold");ShowRow(2,"repeat","warm");ShowRow(3,"directMix","warmMix");
    }
    async void Start_Click(object sender,RoutedEventArgs e)
    {
        if(task!=null){ Start.IsEnabled=false;Start.Content="正在取消…";task.Cancel();return; }
        await TestAsync();
    }
    async Task TestAsync()
    {
        if(Source==null||Cache==null)return;
        using var cancellation=new CancellationTokenSource();
        task=cancellation;
        SourceDisk.IsEnabled=CacheDisk.IsEnabled=Refresh.IsEnabled=Sizes.IsEnabled=false;
        Progress.Visibility=Visibility.Visible;Progress.Value=0;
        Start.Content="取消测试";ResultState.Text="正在写入独占样本";
        Note.Text="正在测试，机械盘活动时间会暂时上升。关闭窗口会先结束测试。";
        ClearResults();
        try{
            await Runner.TestAsync(Source,Cache,SizeMiB,ShowRecord,cancellation.Token);
            if(records.Count!=7||!records["verified"].Cleanup||records["verified"].BytesChecked!=63045632||
               records["directMix"].Writes!=160||records["warmMix"].Writes!=160)throw new Exception("样本或校验记录不完整。");
            var info=records["verified"];
            if(info.CapacityMiB!=SizeMiB||info.AllocatedBytes<=0||info.AllocatedBytes>128L*1048576||
               info.HighestByteExclusive<=((long)SizeMiB-128)*1048576||info.HighestByteExclusive>(long)SizeMiB*1048576)
                throw new Exception("缓存容量或地址校验失败。");
            ResultState.Text=$"校验通过  ·  本轮缓存占用 {info.AllocatedBytes/1048576d:N1} MiB  ·  已清理";
            Note.Text=$"同时写入时，缓存路径向机械盘发起 {records["warmMix"].SourceReads} 次读取。结果只反映本次样本，实际效果取决于重复访问比例。";
        }
        catch(OperationCanceledException){ClearResults();ResultState.Text="测试已取消";Note.Text=Instructions;}
        catch(Exception ex){ClearResults();ResultState.Text="测试未完成";Note.Text=ex.Message;}
        finally {
            task=null;Progress.Visibility=Visibility.Hidden;
            SourceDisk.IsEnabled=CacheDisk.IsEnabled=Refresh.IsEnabled=Sizes.IsEnabled=Start.IsEnabled=true;
            Start.Content="开始缓存测试";
            if(closing)Close();
        }
    }
    internal async Task VerifyAsync(bool sample)
    {
        await LoadDevicesAsync();
        await Task.Delay(1150);Poll();
        if(Source==null||Cache==null||samples.Count==0||!Start.IsEnabled)throw new Exception("设备识别或计数器检查失败。"+Health.Text+Hint.Text);
        if(SizeMiB!=16384||Capacity.Fits(80L<<30,65536)||!Capacity.Fits(90L<<30,65536))throw new Exception("容量边界验证失败");
        Sizes.SelectedItem=new Capacity(65536);
        if(SizeMiB!=65536||!Footprint.Text.Contains("256"))throw new Exception("大容量显示错误");
        Sizes.SelectedItem=new Capacity(16384);
        if(sample){
            if(Source.Letter!="D"||Cache.Letter!="G")throw new Exception("测试盘符不符合授权。");
            var run=TestAsync();
            task?.Cancel();await run;
            if(ResultState.Text!="测试已取消"||!Refresh.IsEnabled)throw new Exception("未正确取消");
            await TestAsync();Poll();
            if(!records.ContainsKey("verified")||records["warmMix"].Hits!=160)throw new Exception("跨盘核验失败。"+Note.Text);
        }
        tick.Stop();
        var output=Path.Combine(Path.GetTempPath(),"DriveBuffer-"+(sample?"sample":"idle"));
        for(int i=0;i<2;i++){
            int width=i==0?1000:870;
            Surface.Measure(new Size(width,double.PositiveInfinity));
            int height=(int)Math.Ceiling(Surface.DesiredSize.Height);
            Surface.Arrange(new Rect(0,0,width,height)); Surface.UpdateLayout();Draw();
            var bitmap=new RenderTargetBitmap(width,height,96,96,PixelFormats.Pbgra32);
            bitmap.Render(Surface);
            var encoder=new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));
            using var f=File.Create($"{output}-{width}.png");
            encoder.Save(f);
        }
        File.WriteAllText(output+".txt",$"{Source.Letter}, {Cache.Letter}, {Busy.Text}, {ResultState.Text}, {Note.Text}");
    }
}
