using System.IO;
using System.Windows;
namespace DriveBuffer;
public partial class App : Application
{
    protected override async void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        var check = e.Args.Length == 1 && e.Args[0] is "--verify" or "--verify-sample";
        try
        {
            var main = new MainWindow();
            if (check)
            {
                await main.VerifyAsync(e.Args[0]=="--verify-sample");
                main.Close();
                Shutdown(0);
            }
            else
            {
                MainWindow=main;
                ShutdownMode=ShutdownMode.OnMainWindowClose;
                main.Show();
                await main.LoadDevicesAsync();
            }
        }
        catch(Exception error)
        {
            if (check)
                File.WriteAllText(Path.Combine(Path.GetTempPath(),"DriveBuffer-verify-error.txt"),error.ToString());
            else
                MessageBox.Show(error.Message,"盘缓",MessageBoxButton.OK,MessageBoxImage.Error);
            Shutdown(1);
        }
    }
}
