using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace DriveCheck;
public partial class MainWindow : Window
{
    readonly TextBlock[,] cells=new TextBlock[4,5];
    Snapshot? current;
    static readonly string[] Letters=["D","F","G"];
    static readonly Brush Amber=new SolidColorBrush(Color.FromRgb(143,83,13));
    public MainWindow()
    {
        InitializeComponent();
        string[] titles=["用途","物理磁盘","介质与接口","卷状态","可用空间"];
        for(int i=0;i<4;i++)
        for(int j=0;j<5;j++){
            var cell=new TextBlock{
                VerticalAlignment=VerticalAlignment.Center,TextTrimming=TextTrimming.CharacterEllipsis,
                TextAlignment=j==4?TextAlignment.Right:TextAlignment.Left,Margin=new Thickness(9,0,7,0),
                FontSize=i==0?13:14,Foreground=(Brush)FindResource(i!=0&&j==0?"Green":"Muted"),
                FontWeight=i!=0&&j==0?FontWeights.SemiBold:FontWeights.Normal
            };
            if(i==0)cell.Text=titles[j];
            Grid.SetColumn(cell,j);Grid.SetRow(cell,i);cells[i,j]=cell;Rows.Children.Add(cell);
        }
        Loaded+=async (_,_)=>await RefreshAsync();
    }
    async void Check_Click(object sender,RoutedEventArgs e)=>await RefreshAsync();
    async Task RefreshAsync()
    {
        Refresh.IsEnabled=false;
        ShowReport(null,null);
        try{ShowReport(await Snapshot.ReadAsync(),null);}
        catch(OperationCanceledException){ShowReport(null,"存储查询超时。请稍后重新检查。");}
        catch(Exception){ShowReport(null,"无法确认磁盘布局，请检查系统存储服务和 Windows PowerShell 后重试。");}
        finally{Refresh.IsEnabled=true;}
    }
    void Boot_Click(object sender,RoutedEventArgs e)
    {
        new BootWindow{Owner=this}.ShowDialog();
        CurrentPhase.Text=BootWindow.ReadState().Title;
    }
    void Pair_Click(object sender,RoutedEventArgs e)
    {
        if(current!=null)new PairWindow(current){Owner=this}.ShowDialog();
    }
    void Message(string value)
    {
        var row=new DockPanel{Margin=new Thickness(1,4,0,4)};
        row.Children.Add(new TextBlock{Text="•",Foreground=Amber,Width=18,FontWeight=FontWeights.Bold});
        row.Children.Add(new TextBlock{Text=value,TextWrapping=TextWrapping.Wrap,LineHeight=21});
        Messages.Children.Add(row);
    }
    internal void ShowReport(Snapshot? snapshot,string? error)
    {
        current=snapshot;
        var boot=BootWindow.ReadState();
        CurrentPhase.Text=boot.Title;
        Pair.IsEnabled=!boot.Installed && snapshot!=null && Plan.Fixed.CheckLayout(snapshot)==null &&
            System.IO.File.Exists(System.IO.Path.Combine(AppContext.BaseDirectory,"DrivePair.exe"));
        var plan=Plan.Fixed;
        var issue=snapshot==null?null:plan.CheckLayout(snapshot);
        Timestamp.Text=snapshot!=null?snapshot.Captured:error==null?"正在读取磁盘信息…":"未能完成检查";
        Mapping.Text=snapshot==null?"等待确认":issue==null?"三块独立物理盘  ·  设备与容量符合规划":"设备或容量待核对";
        Mapping.Foreground=issue!=null?Amber:(Brush)FindResource("Muted");
        for(int i=0;i<3;i++){
            var letter=Letters[i];
            var disk=snapshot?.Find(letter);
            string[] row=[$"{letter}:   "+(i==2?"缓存盘":"目标盘"),"—","—","—","—"];
            if(disk!=null){
                row[1]=$"{disk.Disk}   {disk.Model.Replace("NVMe ","")}";
                row[2]=$"{disk.Kind}  ·  {disk.Bus}";
                row[3]=(!disk.Online?"离线":disk.Healthy?"在线":"需检查")+"  ·  "+disk.Format;
                row[4]=$"{disk.Free/(double)Plan.GiB:N1} GiB";
            } else if(snapshot!=null)row[1]="未识别";
            for(int j=0;j<row.Length;j++){
                cells[i+1,j].Text=row[j];cells[i+1,j].ToolTip=row[j];
            }
        }
        var extra=Letters.Where(x=>snapshot?.Find(x)?.Extras>0);
        Bounds.Text=extra.Any()?$"{string.Join("、",extra)} 盘所在设备另有系统或保留分区。规划仅覆盖指定数据分区。":
            "仅规划 D、F 的数据分区。系统、保留分区和跨边界读取不参与缓存。";
        var cache=snapshot?.Find("G");
        var known=cache!=null && snapshot!.KnownPaging && Plan.PageValid(cache);
        var growth=known?Plan.Growth(cache!)/(double)Plan.GiB:0;
        var remaining=cache==null?0:cache.Free/(double)Plan.GiB-plan.Total-growth;
        bool canDraw=known && remaining>=0;
        PageSize.Width=new GridLength(canDraw?growth:0,GridUnitType.Star);
        PageLegend.Text=known?$"分页增长  {growth:0.##} GiB":"分页待确认";
        PageNote.Text=known?$"保留现有分页位置。G 盘分页文件已分配 {cache!.PageMiB/1024d:0.##} GiB，上限 {cache.MaximumMiB/1024d:0.##} GiB。内存不足时暂停缓存读写。":
            "等待确认分页文件的实际占用和配置上限。";
        LeftSize.Width=new GridLength(canDraw?plan.D:0,GridUnitType.Star);
        RightSize.Width=new GridLength(canDraw?plan.F:0,GridUnitType.Star);
        RestSize.Width=new GridLength(canDraw?remaining:1,GridUnitType.Star);
        DLabel.Text=$"D 盘  {plan.D} GiB";FLabel.Text=$"F 盘  {plan.F} GiB";
        LeftLabel.Text=!known?"余量待确认":remaining>=0?$"预计剩余  {remaining:N1} GiB":$"空间缺口  {-remaining:N1} GiB";
        CapacityNote.Text=known?$"至少需 {plan.NeedFor(cache!)/(double)Plan.GiB:0.000} GiB 可用，含 20 GiB 保留空间和 128 MiB 检查余量。索引约占 {plan.IndexMiB} MiB 非分页内存。":
            "分页增长余量待确认，暂不计算缓存空间。";
        Messages.Children.Clear();
        if(snapshot==null)Message(error??"正在核对磁盘、分页文件和驱动服务…");
        else if(boot.Installed){
            Message(boot.Body);
            Message("实时运行和一键停用请打开“启动与回退”。显示的容量以启用前的要求为准。");
        }
        else foreach(var reason in plan.Blockers(snapshot))Message(reason);
    }
}
