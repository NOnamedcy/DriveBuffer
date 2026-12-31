using System.Security.Cryptography;
using System.Security.Cryptography.Pkcs;
using System.Security.Cryptography.X509Certificates;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace DriveBufferBoot;

internal sealed record Manifest(string Version,string Thumbprint,Dictionary<string,string> Files);
internal sealed record Package(string Root,string Pin,string Thumbprint,DateTimeOffset End,Manifest Data) {
    internal static readonly string[] HostFiles=[
        "DriveBufferBoot.exe","DriveBufferBoot.dll","DriveBufferBoot.runtimeconfig.json",
        "DriveBufferBoot.deps.json","System.ServiceProcess.ServiceController.dll","CandidateControl.exe","DriveRecovery.exe"];
    internal static readonly string[] DriverFiles=["Candidate.inf","DriveBufferCandidate.sys","DriveBufferCandidate.cat"];
    internal const string Envelope="receipt.p7m";
    internal string DriverDirectory=>Path.Combine(Root,"driver");
    internal string Controller=>Path.Combine(Root,"CandidateControl.exe");
    internal static string Digest(string file){
        using var s=File.OpenRead(file);
        return Convert.ToHexString(SHA256.HashData(s));
    }
    internal static void Plain(string path) {
        if((File.GetAttributes(path)&FileAttributes.ReparsePoint)!=0)throw new IOException("路径存在重解析点");
    }
    internal bool Trusted(){
        if(DateTimeOffset.UtcNow>=End)return false;
        foreach(var name in new[]{StoreName.Root,StoreName.TrustedPublisher}){
            using var store=new X509Store(name,StoreLocation.LocalMachine);
            store.Open(OpenFlags.ReadOnly|OpenFlags.OpenExistingOnly);
            if(store.Certificates.Find(X509FindType.FindByThumbprint,Thumbprint,false).Count!=1)return false;
        }
        return true;
    }
    internal static Package Read(string root,string? expected=null) {
        root=Path.TrimEndingDirectorySeparator(Path.GetFullPath(root));
        Plain(root);
        var receipt=Path.Combine(root,Envelope);
        Plain(receipt);
        byte[] bytes=File.ReadAllBytes(receipt);
        var pin=Convert.ToHexString(SHA256.HashData(bytes));
        if(expected!=null && expected!=pin)throw new InvalidDataException("清单指纹不一致");
        var cms=new SignedCms();
        cms.Decode(bytes);
        cms.CheckSignature(true);
        var manifest=JsonSerializer.Deserialize<Manifest>(cms.ContentInfo.Content)??throw new InvalidDataException();
        if(cms.SignerInfos.Count!=1 || cms.SignerInfos[0].Certificate is not X509Certificate2 cert ||
            cms.SignerInfos[0].DigestAlgorithm.Value!="2.16.840.1.101.3.4.2.1" ||
            manifest.Version!="0.8" || manifest.Thumbprint!=cert.Thumbprint ||
            cert.HasPrivateKey || DateTime.UtcNow<cert.NotBefore.ToUniversalTime())throw new InvalidDataException("签名者或版本异常");
        var driver=Path.Combine(root,"driver");
        Plain(driver);
        var entries=Directory.GetFileSystemEntries(driver).Select(Path.GetFileName).ToArray();
        if(entries.Length!=DriverFiles.Length || !DriverFiles.All(f=>entries.Contains(f,StringComparer.OrdinalIgnoreCase)))
            throw new InvalidDataException("延后安装目录必须只有唯一模板、驱动与目录文件");
        var expectedNames=HostFiles.Concat(DriverFiles.Select(n=>"driver/"+n)).ToArray();
        if(manifest.Files.Count!=expectedNames.Length)throw new InvalidDataException("文件清单项数不匹配");
        foreach(var key in expectedNames){
            var file=Path.Combine(root,key);
            Plain(file);
            if(!manifest.Files.TryGetValue(key,out string? hash) || Digest(file)!=hash)
                throw new InvalidDataException("文件摘要不符 "+key);
        }
        var inf=File.ReadAllText(Path.Combine(driver,"Candidate.inf"));
        var rows=Regex.Matches(inf,@"(?im)^%Label%=Candidate,(SCSI\\DiskATA[A-Za-z0-9_.-]{20,72})\r?$");
        string marker="; 盘缓驱动 SHA256 "+manifest.Files["driver/DriveBufferCandidate.sys"];
        if(!inf.StartsWith(marker+"\r\n",StringComparison.Ordinal) || rows.Count!=2 || rows[0].Groups[1].Value.Equals(rows[1].Groups[1].Value,StringComparison.OrdinalIgnoreCase)
           || !inf.Contains("AddFilter=DriveBufferCandidate,,Upper") || !inf.Contains("0.8.0.0") ||
           Regex.IsMatch(inf,@"(?i)UpperFilters|LowerFilters|GenDisk|AddReg|NoHardwareMatch"))
            throw new InvalidDataException("拒绝占位、重复或全类筛选模板");
        return new(root,pin,cert.Thumbprint,cert.NotAfter.ToUniversalTime(),manifest);
    }
    internal bool Matches(string[]? ids){
        if(ids==null || ids.Length!=2)return false;
        var text=File.ReadAllText(Path.Combine(DriverDirectory,"Candidate.inf"));
        return Regex.Matches(text,@"(?im)^%Label%=Candidate,(SCSI\\DiskATA[A-Za-z0-9_.-]{20,72})\r?$")
            .Select(row=>row.Groups[1].Value).SequenceEqual(ids,StringComparer.OrdinalIgnoreCase);
    }
    internal static string? FindPublished(string folder,long length,string hash){
        Plain(folder);
        string? published=null;
        foreach(var file in Directory.EnumerateFiles(folder,"oem*.inf")){
            string name=Path.GetFileName(file);
            if(!Regex.IsMatch(name,@"^oem[0-9]{1,9}\.inf$",RegexOptions.IgnoreCase|RegexOptions.CultureInvariant))continue;
            Plain(file);
            if(new FileInfo(file).Length!=length || Digest(file)!=hash)continue;
            if(published!=null)throw new InvalidDataException("存在多份完全相同的扩展安装文件");
            published=name.ToLowerInvariant();
        }
        return published;
    }
    internal string? Published()=>FindPublished(
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows),"INF"),
        new FileInfo(Path.Combine(DriverDirectory,"Candidate.inf")).Length,Data.Files["driver/Candidate.inf"]);
    internal bool RunningDriver(string image){
        if(string.IsNullOrWhiteSpace(image))return false;
        string path=image.Trim('"');
        if(path.StartsWith(@"\SystemRoot\",StringComparison.OrdinalIgnoreCase))
            path=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows),path[12..]);
        if(path.StartsWith(@"\??\",StringComparison.Ordinal))path=path[4..];
        string store=Path.Combine(Environment.SystemDirectory,"DriverStore","FileRepository")+Path.DirectorySeparatorChar;
        if(!Path.IsPathFullyQualified(path)||!Path.GetFullPath(path).StartsWith(store,StringComparison.OrdinalIgnoreCase)
           || !Path.GetFileName(path).Equals("DriveBufferCandidate.sys",StringComparison.OrdinalIgnoreCase))return false;
        Plain(path);
        return Digest(path)==Data.Files["driver/DriveBufferCandidate.sys"];
    }
}
