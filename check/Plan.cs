using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace DriveCheck;

internal sealed record Volume(string Letter,int Disk,string Model,string Kind,string Bus,string Format,
    bool Fixed,bool Online,bool Healthy,bool Writable,bool System,int Extras,long Start,long Length,int Sector,
    int PhysicalSector,bool DataPartition,long Free,long PageMiB,long MinimumMiB=0,long MaximumMiB=0,string MediumId="",string VolumeId="");

internal sealed record Snapshot(Volume[] Volumes,bool Lab,bool Release,string Captured,
    bool KnownPaging=true,int ModelCount=0,uint? Integrity=null,long Boot=0,string DriverPath="",string[]? Models=null)
{
    [StructLayout(LayoutKind.Sequential)]
    struct IntegrityState { public uint Length,Options; }
    [DllImport("ntdll.dll",ExactSpelling=true)]
    static extern int NtQuerySystemInformation(int kind,ref IntegrityState info,uint size,out uint used);
    static uint? KernelOptions()
    {
        var info=new IntegrityState{Length=(uint)Marshal.SizeOf<IntegrityState>()};
        try{
            return NtQuerySystemInformation(103,ref info,info.Length,out var used)==0 && used==info.Length
                ?info.Options:null;
        }catch(EntryPointNotFoundException){return null;}
    }
    internal string TrustDescription=>Integrity switch {
        null=>"无法读取内核签名策略",
        uint flag when (flag&2)!=0=>"检测到测试签名策略，仍需核对驱动信任",
        uint flag when (flag&1)!=0=>"内核签名检查开启，未启用测试签名",
        _=>"签名策略待核实"
    };
    internal Volume? Find(string letter)
    {
        var matches=Volumes.Where(x=>x.Letter==letter).ToArray();
        return matches.Length==1?matches[0]:null;
    }
    internal static async Task<Snapshot> ReadAsync()
    {
        using var script=typeof(Snapshot).Assembly.GetManifestResourceStream("DriveCheck.Probe.ps1")!;
        using var reader=new StreamReader(script,Encoding.UTF8);
        using var profile=typeof(Snapshot).Assembly.GetManifestResourceStream("DriveCheck.LocalModels.ps1")!;
        using var models=new StreamReader(profile,Encoding.UTF8);
        var path=Path.Combine(Environment.SystemDirectory,@"WindowsPowerShell\v1.0\powershell.exe");
        var options=new ProcessStartInfo(path) {
            UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true,
            StandardOutputEncoding=Encoding.UTF8,StandardErrorEncoding=Encoding.UTF8,WorkingDirectory=Environment.SystemDirectory
        };
        // 参数固定来自嵌入资源，不加载用户配置，也不拼接外部输入。
        foreach(var part in new[]{"-NoProfile","-NonInteractive","-Command",models.ReadToEnd()+"\n"+reader.ReadToEnd()})options.ArgumentList.Add(part);
        using var process=Process.Start(options)??throw new IOException("无法调用存储查询。");
        using var deadline=new CancellationTokenSource(TimeSpan.FromSeconds(35));
        var data=process.StandardOutput.ReadToEndAsync(deadline.Token);
        var errors=process.StandardError.ReadToEndAsync(deadline.Token);
        try{await process.WaitForExitAsync(deadline.Token);}
        catch(OperationCanceledException){
            try{if(!process.HasExited)process.Kill();}catch(InvalidOperationException){}
            throw;
        }
        string json=await data;
        string error=await errors;
        if(process.ExitCode!=0 || error.Length!=0)throw new IOException("无法完成存储查询，请确认系统存储和 CIM 服务可用。");
        var result=JsonSerializer.Deserialize<Snapshot>(json);
        if(result?.Volumes==null || result.Volumes.Any(v=>v==null) || string.IsNullOrWhiteSpace(result.Captured))
            throw new InvalidDataException("磁盘信息不完整。");
        return result with {Integrity=KernelOptions()};
    }
}

internal sealed record Plan(int D,int F)
{
    internal static readonly Plan Fixed=new(32,16);
    internal int Total=>D+F;
    internal int IndexMiB=>Total*4;
    internal const long GiB=1L<<30;
    internal const long Reserve=20*GiB+(128L<<20);
    internal long Need=>Total*GiB+Reserve;
    internal static bool PageValid(Volume g)=>g.MinimumMiB>=0 && g.MaximumMiB<=1048576 &&
        ((g.MinimumMiB==0 && g.MaximumMiB==0 && g.PageMiB==0) ||
         (g.MinimumMiB>0 && g.MinimumMiB<=g.PageMiB && g.PageMiB<=g.MaximumMiB));
    internal static long Growth(Volume g)=>PageValid(g)?(g.MaximumMiB-g.MinimumMiB)<<20:0;
    internal long NeedFor(Volume g)=>Need+Growth(g);

    internal static string? CheckVolume(Volume? v)
    {
        if(v==null)return "未识别或映射不唯一";
        if(!v.Online || !v.Healthy || !v.Writable)return "离线、只读或健康状态异常";
        if(!v.Fixed || v.System || v.Disk<0 || !v.DataPartition || v.Format!="NTFS")return "盘型、文件系统或系统用途不符";
        if(v.Sector is not (512 or 4096) || v.PhysicalSector is not (512 or 4096) ||
           v.Start<=0 || v.Length<=0 || v.Start>long.MaxValue-v.Length || v.Start%4096!=0 || v.Length%v.Sector!=0 ||
           v.Free<0 || v.Free>v.Length || v.PageMiB<0)return "分区边界或扇区不符";
        if(v.Letter=="G")return v is {Kind:"SSD",Bus:"NVMe"}?null:"需要内置 NVMe 固态盘";
        if(v.Letter is not ("D" or "F") || v.Kind!="HDD" || v.Bus!="SATA")return "需要内置 SATA 机械盘";
        if(v.PageMiB>0)return "目标盘承载分页文件";
        return null;
    }
    internal string? CheckLayout(Snapshot snapshot)
    {
        if(this!=Fixed)return "本版仅支持 D 盘 32 GiB 和 F 盘 16 GiB";
        foreach(var letter in new[]{"D","F","G"})
            if(CheckVolume(snapshot.Find(letter)) is string issue)return $"{letter} 盘{issue}";
        if(snapshot.Volumes.Length!=3 || snapshot.Volumes.Select(v=>v.Disk).Distinct().Count()!=3)
            return "必须对应三块独立物理盘";
        var g=snapshot.Find("G")!;
        if(!snapshot.KnownPaging || !PageValid(g))return "分页文件配置与实际占用不一致，或增长上限未知";
        if(g.Free<NeedFor(g))return $"G 盘可用空间须达到 {NeedFor(g)/(double)GiB:0.000} GiB";
        return null;
    }
    // 启动条件和容量核算分开。候选驱动尚未实测，不能以服务名推断已绑定或已启用。
    internal string[] Blockers(Snapshot snapshot)
    {
        var found=new List<string>();
        if(CheckLayout(snapshot) is string problem)found.Add(problem);
        found.Add($"签名信任    {snapshot.TrustDescription}。本地自签版未取得微软签名。");
        string scope=snapshot.ModelCount==2?"当前仅匹配 D、F 两个目标":"硬件标识需复核";
        string state=snapshot.Release||snapshot.Lab?"发现同名服务，尚未确认设备绑定":"未检测到盘缓驱动服务";
        found.Add($"设备绑定    {scope}，{state}。");
        found.Add("内核验证    尚未在内核中核对双盘样本、异常恢复与设备移除。");
        return found.ToArray();
    }
}
