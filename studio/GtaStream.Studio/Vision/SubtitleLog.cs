using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Nodes;
using Anthropic;
using Anthropic.Models.Messages;
using GtaStream.Studio.Game;

namespace GtaStream.Studio.Vision;

/// <summary>
/// Collects what the game's characters say, as material for how Viktor should talk: every 2 s the subtitle strip of
/// the GTA window is checked (tools/gtactl.py subtitle), a new subtitle is read by Claude from a small crop, and each
/// line lands in dialogues.jsonl with speaker colour and where it was said. Mission instructions in the same strip
/// (white, "Warte auf Lamar.") become an "objective_text" event and, for waiting/getting out, a hint to the mod.
/// </summary>
public sealed class SubtitleLog(AnthropicClient client, string model, ModConnection mod, string helper, string path)
{
    private const string Prompt = """
        Das ist der Untertitel-Streifen unten in GTA V (deutsch). Dort steht entweder ein Dialog-Untertitel (eine Figur
        spricht, oft mit farbigem Namen/Text) oder eine Missionsanweisung (weiß, kurze Aufforderung wie "Warte auf
        Lamar.", "Steig in den Wagen.", "Folge Lamar.", "Kehr zu Lamar zurück.", "Fahr zum Autohaus.", farbige Orte/Personen).
        Schreib den Text exakt ab. kind: "dialog", "ziel" oder "keiner" (nichts davon, nur Menüs/Tasten).
        action nur bei "ziel": was der Spieler jetzt tun soll: warten, aussteigen, einsteigen, folgen, hinfahren,
        zurueck, verfolgen, abhaengen (Polizei), kaempfen, andere. Bei "dialog"/"keiner": andere.
        colour: Farbe des Sprechernamens bzw. Textes beim Dialog.
        """;

    private static readonly Dictionary<string, JsonElement> Schema = new()
    {
        ["type"] = JsonSerializer.SerializeToElement("object"),
        ["properties"] = JsonSerializer.SerializeToElement(new
        {
            kind = new { type = "string", @enum = new[] { "dialog", "ziel", "keiner" } },
            text = new { type = "string" },
            colour = new { type = "string", @enum = new[] { "weiss", "gruen", "blau", "orange", "andere" } },
            action = new { type = "string", @enum = new[] { "warten", "aussteigen", "einsteigen", "folgen", "hinfahren", "zurueck", "verfolgen", "abhaengen", "kaempfen", "andere" } },
        }),
        ["required"] = JsonSerializer.SerializeToElement(new[] { "kind", "text", "colour", "action" }),
        ["additionalProperties"] = JsonSerializer.SerializeToElement(false),
    };

    private string _last = "";

    public async Task RunForever(CancellationToken stop)
    {
        var crop = Path.Combine(Path.GetTempPath(), "gtastream-subtitle.jpg");
        while (!stop.IsCancellationRequested)
        {
            try { await Task.Delay(TimeSpan.FromSeconds(2), stop); } catch (OperationCanceledException) { return; }
            try
            {
                if (!mod.IsConnected || !await NewSubtitle(crop)) continue;
                var seenAt = DateTimeOffset.UtcNow;   // when the line appeared; Claude needs a moment to read it
                var line = await Read(await File.ReadAllBytesAsync(crop, stop), stop);
                if (line is null || line.Value.Kind == "keiner" || line.Value.Text.Length < 2 || line.Value.Text == _last) continue;
                _last = line.Value.Text;
                if (line.Value.Kind == "ziel")
                {
                    // Mission instructions are kept too: they say what each step of a mission wants (mission plans).
                    await Append(new JsonObject
                    {
                        ["t"] = seenAt.ToUnixTimeMilliseconds(), ["at"] = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"),
                        ["kind"] = "ziel", ["text"] = line.Value.Text, ["action"] = line.Value.Action,
                    }, stop);
                    await Objective(line.Value.Text, line.Value.Action, stop);
                    continue;
                }
                var who = line.Value.Colour switch
                {
                    "gruen" => "Franklin", "blau" => "Michael", "orange" => "Trevor", _ => "andere Figur",
                };
                var s = mod.LastState;
                var entry = new JsonObject
                {
                    ["t"] = seenAt.ToUnixTimeMilliseconds(),
                    ["at"] = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"),
                    ["kind"] = "dialog",
                    ["colour"] = line.Value.Colour,
                    ["speaker"] = who,
                    ["text"] = line.Value.Text,
                    ["mission"] = (bool?)s?["flags"]?["mission"] == true,
                    ["area"] = (string?)s?["world"]?["area"],
                    ["character"] = (string?)s?["player"]?["character"],
                };
                await Append(entry, stop);
            }
            catch (Exception e) when (e is not OperationCanceledException) { Console.WriteLine($"[dialog] {e.GetType().Name}: {e.Message}"); }
        }
    }

    private Task Append(JsonObject entry, CancellationToken ct) =>
        File.AppendAllTextAsync(path, entry.ToJsonString(new JsonSerializerOptions
            { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping }) + "\n", ct);

    /// <summary>
    /// A mission instruction: goes to Viktor as an event, and "warten"/"aussteigen" also straight to the mod as a
    /// short hint (the mod cannot read this line itself; Matthias 30.11.: Viktor drove off while it said "Warte auf Lamar").
    /// </summary>
    private async Task Objective(string text, string action, CancellationToken ct)
    {
        Console.WriteLine($"[ziel] {text} ({action})");
        mod.Raise(new ModEvent("objective_text", new() { ["text"] = text, ["action"] = action }, DateTimeOffset.UtcNow));
        var hint = action switch { "warten" => "wait", "aussteigen" => "exit", _ => null };
        if (hint is null || (string?)mod.State?["mode"] != "autopilot") return;
        var outcome = await mod.Command("mission.hint", new JsonObject { ["action"] = hint, ["seconds"] = hint == "wait" ? 20 : 10 },
            TimeSpan.FromSeconds(3), null, ct);
        if (!outcome.Accepted) Console.WriteLine($"[ziel] Hinweis abgelehnt: {outcome.Reason}");
    }

    private async Task<bool> NewSubtitle(string crop)
    {
        using var p = Process.Start(new ProcessStartInfo("python3", $"-I {helper} subtitle {crop}")
            { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false })!;
        await p.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(10));
        return p.ExitCode == 0;
    }

    private async Task<(string Kind, string Text, string Colour, string Action)?> Read(byte[] jpeg, CancellationToken ct)
    {
        var response = await client.Messages.Create(new MessageCreateParams
        {
            Model = model,
            MaxTokens = 1024,
            OutputConfig = new OutputConfig { Effort = Effort.Low, Format = new JsonOutputFormat { Schema = Schema } },
            Messages =
            [
                new UserMessageParam
                {
                    Content = new List<ContentBlockParam>
                    {
                        new ImageBlockParam { Source = new Base64ImageSource { Data = Convert.ToBase64String(jpeg), MediaType = MediaType.ImageJpeg } },
                        new TextBlockParam { Text = Prompt },
                    },
                },
            ],
        }, ct);
        CostMeter.Claude("dialog", model, response);
        if (response.StopReason != "end_turn") return null;
        var json = string.Concat(response.Content.Select(b => b.Value).OfType<TextBlock>().Select(t => t.Text));
        using var doc = JsonDocument.Parse(json);
        var r = doc.RootElement;
        return (r.GetProperty("kind").GetString() ?? "keiner", r.GetProperty("text").GetString()?.Trim() ?? "",
            r.GetProperty("colour").GetString() ?? "andere", r.GetProperty("action").GetString() ?? "andere");
    }
}
