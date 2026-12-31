using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace DriveCheck;
public partial class PairWindow : Window
{
    readonly Snapshot snapshot;
    readonly TextBlock[,] cells=new TextBlock[5,5];
    CancellationTokenSource? active;
    bool close;
    internal PairWindow(Snapshot snapshot)
    {
        InitializeComponent();
        this.snapshot=snapshot;
        string[] captions=["目标与场景","直读均值","缓存均值","缓存 P95","缓存命中"];
        string[] rows=["","D    重复读取","D    同时写入","F    重复读取","F    同时写入"];
        for(int i=0;i<5;i++)
        for(int j=0;j<5;j++){
            var cell=new TextBlock{
                VerticalAlignment=VerticalAlignment.Center,
                TextAlignment=j==0?TextAlignment.Left:TextAlignment.Right,Margin=new Thickness(8,0,9,0),
                FontSize=i==0?13:14,Foreground=i!=0&&j==2?new SolidColorBrush(Color.FromRgb(0,111,92)):new SolidColorBrush(Color.FromRgb(56,79,72)),
                FontWeight=i!=0&&j==2?FontWeights.SemiBold:FontWeights.Normal,
                Text=i==0?captions[j]:j==0?rows[i]:"—"
            };
            Grid.SetColumn(cell,j);Grid.SetRow(cell,i);cells[i,j]=cell;Table.Children.Add(cell);
        }
        Closing+=(_,e)=>{if(active!=null){e.Cancel=true;close=true;active.Cancel();}};
    }
    internal void Display(PairReport report)
    {
        for(int i=1;i<=4;i++){
            string drive=i<3?"D":"F";
            var direct=report.Find(drive,i%2==0?"directMix":"repeat");
            var cached=report.Find(drive,i%2==0?"warmMix":"warm");
            cells[i,1].Text=$"{direct.MeanMs:F3} ms";cells[i,2].Text=$"{cached.MeanMs:F3} ms";
            cells[i,3].Text=$"{cached.P95Ms:F3} ms";cells[i,4].Text=$"{cached.Hits} / {cached.Reads}";
        }
        var initial=report.Rows.Where(row=>row.Stage=="observe").ToArray();
        var scan=report.Rows.Where(row=>row.Stage=="checked").ToArray();
        FirstReads.Text=$"{initial.Sum(row=>row.Bypass)} / {initial.Sum(row=>row.Reads)} 次";
        Skipped.Text=$"{scan.Sum(row=>row.ScanSkipped)} / {scan.Sum(row=>row.ScanReads)} 次";
        ScanTraffic.Text=$"{scan.Sum(row=>row.ScanSavedBytes)/1048576d:0.###} MiB";
        Status.Text=$"验证通过  ·  G 盘实际占用 {report.Bytes/1048576d:0.##} MiB  ·  已清理 4 个文件";
        var proof=report.Rows.Last();
        Detail.Text=$"双盘样本回放通过，探测读取 {proof.ProbeReads} 次，命中 {proof.ProbeHits} 次。覆写后旧页已失效，缓存损坏回源通过。分页增长预留 {proof.PageGrowthMiB/1024d:0.##} GiB。";
    }
    async void Run_Click(object sender,RoutedEventArgs e)
    {
        if(active!=null){Run.IsEnabled=false;Run.Content="正在取消…";active.Cancel();return;}
        using var cancel=new CancellationTokenSource();
        active=cancel;
        Run.Content="取消验证";
        for(int i=1;i<=4;i++)for(int j=1;j<=4;j++)cells[i,j].Text="—";
        FirstReads.Text=Skipped.Text=ScanTraffic.Text="—";
        Status.Text="正在核对设备并运行样本…";
        Detail.Text="等待两盘同时完成读写、内容校验与文件清理。";
        try{Display(await PairReport.RunAsync(snapshot,cancel.Token));}
        catch(OperationCanceledException){Status.Text="验证已取消";Detail.Text="本轮没有完整结果。";}
        catch(Exception ex){Status.Text="验证未通过";Detail.Text=ex is IOException or TimeoutException or InvalidDataException?ex.Message:"请核对工具文件是否齐全，重新检查磁盘。";}
        finally{active=null;Run.Content="再运行一次";Run.IsEnabled=true;if(close)Close();}
    }
}
