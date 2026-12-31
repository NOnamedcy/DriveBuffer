using System.IO;
using System.Text.Json;

namespace DriveBufferBoot;
internal sealed class Journal(string root) {
    internal const string Product="DriveBuffer08";
    internal static string Home=>Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),Product);
    internal string StatePath=>Path.Combine(root,"status.json");
    internal string StopPath=>Path.Combine(root,"STOP.flag");
    internal bool Inhibited{
        get{
            try{_ = File.GetAttributes(StopPath);return true;}
            catch(FileNotFoundException){return false;}
            catch(IOException){return true;}
            catch(UnauthorizedAccessException){return true;}
        }
    }
    internal static void Atomic(string path,byte[] data) {
        var temp=path+"."+Guid.NewGuid().ToString("N")+".new";
        try{
            using(var f=new FileStream(temp,FileMode.CreateNew,FileAccess.Write,FileShare.None,4096,FileOptions.WriteThrough)){
                f.Write(data);
                f.Flush(true);
            }
            File.Move(temp,path,true);
        }finally{
            if(File.Exists(temp))File.Delete(temp);
        }
    }
    internal void Inhibit()=>Atomic(StopPath,"STOP"u8.ToArray());
    internal void Save(Record record)=>Atomic(StatePath,JsonSerializer.SerializeToUtf8Bytes(record with{At=DateTimeOffset.UtcNow.ToUnixTimeSeconds()}));
    internal Record Load(){
        using var file=new FileStream(StatePath,FileMode.Open,FileAccess.Read,FileShare.Read|FileShare.Delete);
        var s=JsonSerializer.Deserialize<Record>(file)??throw new InvalidDataException("启动状态为空");
        if(!Enum.IsDefined(s.Phase) || s.Session==null || s.Session.Length is not (0 or 16) ||
          !s.Session.All(Uri.IsHexDigit) || s.Session=="0000000000000000" ||
          (s.Phase is Phase.Checking or Phase.Active && s.Session.Length!=16) ||
          (s.Phase is Phase.Staging or Phase.Pending or Phase.Stopped or Phase.Blocked && s.Session.Length!=0) ||
          s.Package==null || s.Identity==null || s.Detail==null)
            throw new InvalidDataException("启动状态异常");
        return s;
    }
    internal FileStream Enter()=>new(Path.Combine(root,"control.lock"),FileMode.OpenOrCreate,FileAccess.ReadWrite,FileShare.None);
}
