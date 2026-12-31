using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace DriveBuffer;
internal record Disk(string Letter,int DiskId,string Kind,int Bus,string Model,long Free)
{
    public override string ToString() => $"{Letter}:   {Model}";
    public static Disk Parse(string line) {
        using var doc=JsonDocument.Parse(line);
        var j=doc.RootElement;
        string Text(string key)=>j.GetProperty(key).GetString()??"";
        return new Disk(Text("letter"),j.GetProperty("disk").GetInt32(),Text("kind"),j.GetProperty("bus").GetInt32(),Text("model"),j.GetProperty("free").GetInt64());
    }
}
internal record Capacity(int MiB) {
    internal static readonly int[] Values=[32,64,128,1024,2048,4096,8192,16384,32768,49152,65536];
    internal static bool Fits(long free,int size)=>size<=128 ? free>(2L<<30) : free>=((long)size+20480)<<20;
    public override string ToString()=>MiB<1024?$"{MiB} MiB":$"{MiB/1024} GiB"+(MiB==16384?"    ·    推荐":"");
}
internal record Reading(string Stage,int Reads,int Hits,int SourceReads,int Bypass,int Writes,double MeanMs,double P95Ms,double WallMs,bool Cleanup,long BytesChecked,int CapacityMiB,long AllocatedBytes,long HighestByteExclusive);
internal static class Runner
{
    static readonly JsonSerializerOptions Options=new(){PropertyNameCaseInsensitive=true};
    public static async Task<List<Disk>> ListAsync(CancellationToken token) {
        var result=new List<Disk>();
        await RunAsync(["--list"],s=>result.Add(Disk.Parse(s)),token);
        return result;
    }
    public static async Task TestAsync(Disk source,Disk cache,int size,Action<Reading> onRow,CancellationToken token) {
        if(source.Kind!="hdd"||cache.Kind!="ssd"||source.DiskId==cache.DiskId||cache.Bus==7||source.Bus==7||
           !Capacity.Values.Contains(size) || !Capacity.Fits(cache.Free,size))throw new Exception("请选择两块不同的内置磁盘。");
        await RunAsync(["--desktop",source.Letter,cache.Letter,size.ToString()],line=>{
            var r=JsonSerializer.Deserialize<Reading>(line,Options)??throw new InvalidDataException();
            onRow(r);
        },token);
    }
    static async Task RunAsync(string[] args,Action<string> line,CancellationToken token)
    {
        var path=Path.Combine(AppContext.BaseDirectory,"DriveBench.exe");
        if (!File.Exists(path))throw new FileNotFoundException("缺少 DriveBench.exe，请解压完整工具包。");
        var psi=new ProcessStartInfo(path) {UseShellExecute=false,CreateNoWindow=true,RedirectStandardInput=true,RedirectStandardOutput=true,RedirectStandardError=true};
        foreach(var a in args)psi.ArgumentList.Add(a);
        using var proc=Process.Start(psi)??throw new Exception("无法启动测试进程。");
        using var timeout=CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(TimeSpan.FromSeconds(120));
        using var registration=timeout.Token.Register(()=>{
            try{proc.StandardInput.WriteLine("cancel");}catch(InvalidOperationException){}catch(IOException){}
        });
        var err=proc.StandardError.ReadToEndAsync();
        while(await proc.StandardOutput.ReadLineAsync() is { } s)line(s);
        await proc.WaitForExitAsync();
        token.ThrowIfCancellationRequested();
        if(timeout.IsCancellationRequested)throw new TimeoutException("测试超时，请等硬盘空闲后再试。");
        if(proc.ExitCode!=0)throw new Exception((await err).Trim() switch {
            "sample-create" or "data-dir"=>"不能创建临时文件，请检查磁盘根目录权限和 D 盘工作目录。",
            "unsafe-pair" =>"盘符已变化或可用空间不足，请刷新，确保两盘各留 2 GiB。",
            "busy"=>"已有测试正在进行，请等待结束。",
            "integrity" or "invalidation" or "mismatch"=>"数据校验失败，结果无效。",
            "cleanup"=>"未确认样本清理，请检查盘根目录及 D 盘的测试目录。",
            "sparse" or "allocation"=>"无法确认按需分配的空间，已中止。可选 128 MiB 再试。",
            "reserve"=>"固态盘剩余空间不足，请减小上限，至少预留 20 GiB。",
            "cache-io"=>"缓存读写异常，本次结果无效。",
            _=>"样本读写失败，请检查磁盘连接与可用空间。"
        });
    }
}
