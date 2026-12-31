using System.Runtime.InteropServices;
namespace DriveBuffer;

internal readonly record struct Sample(double Busy,double Read,double Write,double Queue);
internal sealed class Meter : IDisposable
{
    [DllImport("pdh.dll", CharSet=CharSet.Unicode)]
    static extern uint PdhOpenQueryW(string? source, UIntPtr cookie, out IntPtr query);
    [DllImport("pdh.dll", CharSet=CharSet.Unicode)]
    static extern uint PdhAddEnglishCounterW(IntPtr query,string path,UIntPtr data,out IntPtr counter);
    [DllImport("pdh.dll")] static extern uint PdhCollectQueryData(IntPtr query);
    [DllImport("pdh.dll")] static extern uint PdhCloseQuery(IntPtr query);
    [DllImport("pdh.dll", CharSet=CharSet.Unicode)]
    static extern uint PdhGetFormattedCounterArrayW(IntPtr counter,uint flags,ref uint bytes,out uint count,IntPtr buffer);

    [StructLayout(LayoutKind.Sequential)]
    struct Item { public IntPtr Name; public uint Status; public double Value; }
    readonly IntPtr[] counters=new IntPtr[4];
    IntPtr query;

    public Meter()
    {
        if (PdhOpenQueryW(null,0,out query)!=0)throw new Exception("Windows 性能计数器不可用");
        string[] names=["% Idle Time","Disk Read Bytes/sec","Disk Write Bytes/sec","Current Disk Queue Length"];
        for(int i=0;i<names.Length;i++)
            if(PdhAddEnglishCounterW(query,@"\PhysicalDisk(*)\"+names[i],0,out counters[i])!=0)
            { Dispose();throw new Exception("无法读取物理盘性能计数器"); }
        PdhCollectQueryData(query);
    }
    static double? Counter(IntPtr handle,int disk)
    {
        const uint format=0x8200;
        uint bytes=0;
        PdhGetFormattedCounterArrayW(handle,format,ref bytes,out _,IntPtr.Zero);
        if (bytes==0||bytes>4000000)return null;
        IntPtr ptr=Marshal.AllocHGlobal((int)bytes);
        try
        {
            if(PdhGetFormattedCounterArrayW(handle,format,ref bytes,out uint count,ptr)!=0)return null;
            for(int i=0;i<count;i++)
            {
                var item=Marshal.PtrToStructure<Item>(ptr+i*Marshal.SizeOf<Item>());
                var text=Marshal.PtrToStringUni(item.Name)?.Split(' ')[0];
                if(int.TryParse(text,out int id)&&id==disk&&item.Status<2&&double.IsFinite(item.Value))
                    return item.Value;
            }
            return null;
        }
        finally{Marshal.FreeHGlobal(ptr);}
    }
    public Sample? Read(int disk)
    {
        if (query==IntPtr.Zero || PdhCollectQueryData(query)!=0)return null;
        var v=counters.Select(c=>Counter(c,disk)).ToArray();
        if(v.Any(x=>!x.HasValue))return null;
        return new Sample(Math.Clamp(100-v[0]!.Value,0,100),v[1]!.Value/1048576,v[2]!.Value/1048576,v[3]!.Value);
    }
    public void Dispose(){if(query!=IntPtr.Zero){PdhCloseQuery(query);query=IntPtr.Zero;}}
}
