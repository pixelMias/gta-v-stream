using System.Text.Json.Nodes;
using System.Diagnostics;
using Anthropic;
using Anthropic.Models.Messages;
using GtaStream.Studio.Game;

namespace GtaStream.Studio.Vision;

/// <summary>
/// Reads the texts the game shows but scripts cannot read back: the tutorial/help box top left (whenever the mod
/// reports one) and the mission title bottom right (right after a mission starts). Each new text is handed to the
/// AI player as a mod event ("help_text", "mission_title"), as if the game had said it.
/// </summary>
public sealed class ScreenReader(AnthropicClient client, string model, ModConnection mod, string helper)
{
    private string _lastHelp = "";
    private DateTimeOffset _titleUntil = DateTimeOffset.MinValue;
    private DateTimeOffset _lastHelpRead = DateTimeOffset.MinValue;

    public void Attach() => mod.Event += e =>
    {
        // The title fades in after the mission starts and stays a few seconds.
        if (e.Name == "mission_started") _titleUntil = DateTimeOffset.UtcNow.AddSeconds(12);
    };

    public async Task RunForever(CancellationToken stop)
    {
        var tries = 0;
        while (!stop.IsCancellationRequested)
        {
            try { await Task.Delay(TimeSpan.FromSeconds(2), stop); } catch (OperationCanceledException) { return; }
            try
            {
                var now = DateTimeOffset.UtcNow;
                if (now < _titleUntil && tries++ % 2 == 0)
                {
                    var title = await Read(0.50, 0.84, 0.50, 0.16,
                        "Unten rechts steht vielleicht ein Missionstitel in großer Schrift (z. B. \"Franklin und Lamar\"). " +
                        "Antworte nur mit dem Titel, ohne Straßen- oder Ortsnamen. Ist keiner zu sehen: leer.", stop);
                    if (title is { Length: > 2 })
                    {
                        _titleUntil = DateTimeOffset.MinValue;
                        Console.WriteLine($"[bildtext] Mission: {title}");
                        mod.Raise(new ModEvent("mission_title", new() { ["name"] = title }, now));
                    }
                }
                if ((bool?)mod.State?["flags"]?["help"] == true && now - _lastHelpRead > TimeSpan.FromSeconds(4))
                {
                    _lastHelpRead = now;
                    var help = await Read(0.0, 0.0, 0.45, 0.30,
                        "Oben links ist ein Hilfe-Kasten aus GTA V. Schreib seinen Text exakt ab; Tastensymbole als " +
                        "[Taste] in eckigen Klammern. Ist kein Kasten zu sehen: leer.", stop);
                    help = CleanHelp(help);
                    if (help is { Length: > 3 } && help != _lastHelp)
                    {
                        _lastHelp = help;
                        Console.WriteLine($"[bildtext] Hinweis: {help}");
                        mod.Raise(new ModEvent("help_text", new() { ["text"] = help }, now));
                        // A hint the mod can act on itself (Matthias 3.12.: "die Hinweise sollte man mit in Betracht ziehen").
                        var action = HelpAction(help);
                        // Also while a human steers: 5.12. "Vermeide es, die Bewohner zu alarmieren" showed one second
                        // before the handover and was lost. The mod only acts on hints in autopilot anyway.
                        if (action is not null)
                        {
                            var seconds = action switch { "sneak" => 240, "takedown" => 90, _ => 45 };
                            var outcome = await mod.Command("mission.hint", new JsonObject { ["action"] = action, ["seconds"] = seconds },
                                TimeSpan.FromSeconds(3), null, stop);
                            Console.WriteLine($"[bildtext] Hinweis an den Mod: {action} ({(outcome.Accepted ? "angenommen" : outcome.Reason)})");
                        }
                    }
                }
            }
            catch (Exception e) when (e is not OperationCanceledException) { Console.WriteLine($"[bildtext] {e.GetType().Name}: {e.Message}"); }
        }
    }

    /// <summary>
    /// The hint text as the game shows it, or null. Haiku sometimes answers around the text ("Der Text im Kasten oben
    /// links lautet: …", "Das Bild zeigt allerdings keine GTA-V-Oberfläche …") and breaks lines differently each time;
    /// 3.–5.12. the same hint came back with new line breaks, counted as new and woke Viktor three times in four
    /// minutes (each time "fight" in "Komplikationen"). Whitespace is folded, the preamble cut, commentary dropped.
    /// </summary>
    public static string? CleanHelp(string? help)
    {
        if (help is null) return null;
        var t = System.Text.RegularExpressions.Regex.Replace(help, @"\s+", " ").Trim();
        var colon = t.IndexOf("lautet:", StringComparison.OrdinalIgnoreCase);
        if (colon >= 0) t = t[(colon + "lautet:".Length)..].Trim();
        // Commentary about the picture instead of (or after) the text.
        foreach (var meta in new[] { "Das Bild zeigt", "Im Bild ist", "Ich sehe", "Kein Kasten", "Kein Hilfe-Kasten", "keine GTA" })
        {
            var at = t.IndexOf(meta, StringComparison.OrdinalIgnoreCase);
            if (at >= 0) t = t[..at].Trim();
        }
        t = t.Trim('"', '„', '“', ' ');
        return t.Length > 3 ? t : null;
    }

    /// <summary>
    /// The help box as a mod hint: "Drücke [Leertaste], um über das Auto auf das Dach zu klettern" means the blue
    /// car is a step to climb, not a car to get into ("Komplikationen", 3.12.). Null when the mod has nothing to do.
    /// </summary>
    public static string? HelpAction(string help)
    {
        var t = help.ToLowerInvariant();
        if (t.Contains("klettern") || t.Contains("klettere")) return "climb";
        // "Vermeide es, die Bewohner zu alarmieren": leave the unarmed residents alone, move in stealth mode
        if (t.Contains("alarmier") || t.Contains("unbemerkt") || t.Contains("nicht entdeck")) return "sneak";
        // "… schleiche dich von hinten an einen Gegner an … Drücke dann [R], um ihn bewusstlos zu schlagen": only then
        // is an unarmed person a target (5.12.: the red dots in Michael's house are the family to avoid).
        if (t.Contains("bewusstlos")) return "takedown";
        // "Halte [H] gedrückt, um das Fahrzeug abzusetzen" at the drop-off (Tonya's tow job, 3.12.). Not "sollte bald
        // abgekoppelt werden", which shows right after hooking.
        if (t.Contains("abzusetzen") || t.Contains("absetzen")) return "detach";
        return null;
    }

    private async Task<string?> Read(double x, double y, double w, double h, string prompt, CancellationToken ct)
    {
        var file = Path.Combine(Path.GetTempPath(), "gtastream-text.jpg");
        var inv = System.Globalization.CultureInfo.InvariantCulture;
        using (var p = Process.Start(new ProcessStartInfo("python3",
                   $"-I {helper} crop {x.ToString(inv)} {y.ToString(inv)} {w.ToString(inv)} {h.ToString(inv)} {file}")
                   { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false })!)
        {
            await p.WaitForExitAsync(ct).WaitAsync(TimeSpan.FromSeconds(10), ct);
            if (p.ExitCode != 0) return null;
        }
        var response = await client.Messages.Create(new MessageCreateParams
        {
            Model = model,
            MaxTokens = 1024,
            OutputConfig = new OutputConfig { Effort = Effort.Low },
            Messages =
            [
                new UserMessageParam
                {
                    Content = new List<ContentBlockParam>
                    {
                        new ImageBlockParam { Source = new Base64ImageSource { Data = Convert.ToBase64String(await File.ReadAllBytesAsync(file, ct)), MediaType = MediaType.ImageJpeg } },
                        new TextBlockParam { Text = prompt },
                    },
                },
            ],
        }, ct);
        CostMeter.Claude("bildtext", model, response);
        if (response.StopReason != "end_turn") return null;
        var text = string.Concat(response.Content.Select(b => b.Value).OfType<TextBlock>().Select(t => t.Text)).Trim().Trim('"');
        if (text.Length > 300) text = text[..300];
        return text is "" or "leer" or "Leer" ? null : text;
    }
}
