using System.Text;

namespace GtaStream.Studio;

/// <summary>Everything the studio host prints also lands in a log file (GTASTREAM_LOG, default studio.log), with time.</summary>
public sealed class TeeLog(TextWriter console, StreamWriter file) : TextWriter
{
    private bool _lineStart = true;
    public override Encoding Encoding => Encoding.UTF8;

    public override void Write(char value)
    {
        console.Write(value);
        lock (file)
        {
            if (_lineStart) file.Write(DateTime.Now.ToString("HH:mm:ss "));
            file.Write(value);
            _lineStart = value == '\n';
            if (_lineStart) file.Flush();
        }
    }

    public static void Install(string path)
    {
        try
        {
            var file = new StreamWriter(path, append: true, Encoding.UTF8);
            Console.SetOut(new TeeLog(Console.Out, file));
            Console.WriteLine($"[start] Log: {Path.GetFullPath(path)}");
        }
        catch (IOException e) { Console.WriteLine($"[start] kein Log-File ({e.Message})"); }
    }
}
