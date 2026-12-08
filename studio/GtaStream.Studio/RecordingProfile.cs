using Anthropic;
using GtaStream.Studio.Game;
using GtaStream.Studio.Vision;

namespace GtaStream.Studio;

/// <summary>
/// The studio host while Matthias plays himself: the mod records missions, routes and speakers on its own
/// (GtaStream-Aufnahme/), this only adds what the mod cannot read, the subtitle text, to dialogues.jsonl.
/// Waits for GTA, survives game restarts, costs only the small subtitle crops read by Claude.
/// </summary>
public static class RecordingProfile
{
    public static async Task<int> Run(Func<string, string?> env)
    {
        Console.WriteLine("[aufnahme] Profil Aufnahme: nur Untertitel mitschreiben, Viktor, Regie und Stimmen bleiben aus");
        if (env("ANTHROPIC_API_KEY") is null)
        {
            Console.Error.WriteLine("[aufnahme] ANTHROPIC_API_KEY fehlt in .env: ohne ihn keine Dialogtexte");
            return 1;
        }
        if (!File.Exists("tools/gtactl.py"))
        {
            Console.Error.WriteLine("[aufnahme] tools/gtactl.py nicht gefunden (im Repo-Ordner starten)");
            return 1;
        }
        var mod = new ModConnection(new Uri(env("GTASTREAM_MOD_URL") ?? "ws://127.0.0.1:7777/agent"));
        var file = env("GTASTREAM_DIALOGUE_FILE") ?? "dialogues.jsonl";
        var dialogues = new SubtitleLog(new AnthropicClient(), env("GTASTREAM_VISION_MODEL") ?? "claude-haiku-5-5", mod,
            Path.GetFullPath("tools/gtactl.py"), file);
        Console.WriteLine($"[aufnahme] Untertitel nach {Path.GetFullPath(file)}; wartet auf GTA");
        mod.HelloReceived += _ => Console.WriteLine("[aufnahme] mit dem Mod verbunden");

        using var stop = new CancellationTokenSource();
        Console.CancelKeyPress += (_, e) => { e.Cancel = true; stop.Cancel(); };
        await Task.WhenAll(mod.RunForever(stop.Token), dialogues.RunForever(stop.Token));
        return 0;
    }
}
