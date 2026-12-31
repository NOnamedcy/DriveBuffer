using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace DriveCheck;
internal record PairRow(string Drive,string Stage,int Reads,int Hits,int SourceReads,int Bypass,int Writes,
    double MeanMs,double P95Ms,int CapacityMiB,long HighestByteExclusive,long AllocatedBytes,int CorruptDetected,
    int UnexpectedErrors,long BytesCompared,bool Cleanup,int FilesRemoved,int SourceD,int SourceF,int CacheG,
    int CapacityGiB,bool SameOffsets,bool Isolated,int ScanReads,int ScanSkipped,long ScanSavedBytes,long AdmissionBytes,
    int ProbeFiles,int ProbeHits,int ProbeReads,long PageGrowthMiB);
internal record PairReport(PairRow[] Rows,long Bytes)
{
    internal PairRow Find(string drive,string stage)=>Rows.Single(x=>x.Drive==drive && x.Stage==stage);
    internal static PairReport Parse(string data,Snapshot actual)
    {
        var settings=new JsonSerializerOptions{PropertyNameCaseInsensitive=true};
        var rows=data.Split('\n',StringSplitOptions.RemoveEmptyEntries|StringSplitOptions.TrimEntries)
            .Select(line=>JsonSerializer.Deserialize<PairRow>(line,settings)??throw new InvalidDataException()).ToArray();
        var last=rows.LastOrDefault();
        if(rows.Length!=17 || last is not {Stage:"pairVerified",Isolated:true,SameOffsets:true,Cleanup:true,FilesRemoved:4,CapacityGiB:48,
           ProbeFiles:2,ProbeReads:10,ProbeHits:4} || actual.Find("G") is not Volume cache ||
           last.PageGrowthMiB!=(Plan.Growth(cache)>>20)
           || last.SourceD!=actual.Find("D")?.Disk || last.SourceF!=actual.Find("F")?.Disk ||
           last.CacheG!=actual.Find("G")?.Disk || Plan.Fixed.CheckLayout(actual)!=null)
            throw new InvalidDataException("本次检查的设备或清理记录不完整。");
        var report=new PairReport(rows,last.AllocatedBytes);
        long total=0;
        foreach(string drive in new[]{"D","F"}){
            var check=report.Find(drive,"checked");
            if(check.CapacityMiB!=(drive=="D"?32768:16384) || check.HighestByteExclusive!=(long)check.CapacityMiB*1048576 ||
               check.CorruptDetected!=(drive=="D"?1:0) || check.UnexpectedErrors!=0 ||
               check.ScanReads!=128 || check.ScanSkipped!=98 || check.ScanSavedBytes!=15*65536 ||
               check.AdmissionBytes!=160*65536 || check.BytesCompared!=(160*7+128+4)*65536 || check.AllocatedBytes is <=0 or >64*1048576)
                throw new InvalidDataException("故障注入、地址或字节核对失败。");
            total+=check.AllocatedBytes;
            foreach(string stage in new[]{"direct","observe","cold","repeat","warm","directMix","warmMix"}){
                var item=report.Find(drive,stage);
                var hits=stage is "warm" or "warmMix"?160:0;
                if(item.Reads!=160 || item.Hits!=hits || item.SourceReads!=160-hits || item.Bypass!=(stage=="observe"?160:0) ||
                   item.Writes!=(stage.EndsWith("Mix")?160:0) || item.MeanMs<=0 || item.P95Ms<=0)
                    throw new InvalidDataException("读写计数或计时报告异常。");
            }
        }
        if(total!=report.Bytes)throw new InvalidDataException("缓存分配信息不一致。");
        return report;
    }
    internal static async Task<PairReport> RunAsync(Snapshot original,CancellationToken token)
    {
        var latest=await Snapshot.ReadAsync();
        token.ThrowIfCancellationRequested();
        if(Plan.Fixed.CheckLayout(latest)!=null || latest.Volumes.Any(v=>
           original.Find(v.Letter) is not Volume old || old.Disk!=v.Disk || old.Model!=v.Model ||
           old.Start!=v.Start || old.Length!=v.Length || old.MaximumMiB!=v.MaximumMiB || old.MinimumMiB!=v.MinimumMiB))throw new InvalidDataException("设备或分区已变化，请重新检查。");
        var psi=new ProcessStartInfo(Path.Combine(AppContext.BaseDirectory,"DrivePair.exe")){
            CreateNoWindow=true,UseShellExecute=false,RedirectStandardOutput=true,RedirectStandardError=true,
            RedirectStandardInput=true,WorkingDirectory=AppContext.BaseDirectory
        };
        psi.ArgumentList.Add("--desktop-pair");
        using var process=Process.Start(psi)??throw new IOException("无法启动样本工具。");
        using var deadline=CancellationTokenSource.CreateLinkedTokenSource(token);
        deadline.CancelAfter(TimeSpan.FromMinutes(2));
        using var register=deadline.Token.Register(()=>{
            try{process.StandardInput.WriteLine("cancel");}catch(InvalidOperationException){}catch(IOException){}
        });
        var stdout=process.StandardOutput.ReadToEndAsync();
        var stderr=process.StandardError.ReadToEndAsync();
        await process.WaitForExitAsync();
        string error=(await stderr).Trim(),data=await stdout;
        if(error=="cleanup")throw new IOException("未能确认临时文件已清理。");
        token.ThrowIfCancellationRequested();
        if(deadline.IsCancellationRequested)throw new TimeoutException("测试超时。");
        if(process.ExitCode!=0)throw new IOException(error switch{
            "busy"=>"另一组样本正在运行。",
            string cause when cause.StartsWith("probe-")=>"独立样本的簇位置、写入失效或数据核对失败，本轮已终止。",
            string cause when cause.StartsWith("paging-")=>"分页配置或增长余量发生变化，本轮已终止。",
            "sample-create" or "data-dir"=>"无法独占新建临时文件，请检查普通用户写入权限。",
            "unsafe-pair" or "disk-changed" or "path-changed" or "volume"=>"磁盘或路径不符合要求，已停止。",
            _=>"样本验证未通过。请检查磁盘状态。"
        });
        return Parse(data,latest);
    }
}
