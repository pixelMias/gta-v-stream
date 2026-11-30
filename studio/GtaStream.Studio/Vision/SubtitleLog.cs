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
/// line lands in dialogues.jsonl with speaker colour and where it was said. Never touches the game itself.
/// </summary>
public sealed class SubtitleLog(AnthropicClient client, string model, ModConnection mod, string helper, string path)
{
    private const string Prompt = """
        Das ist der Untertitel-Streifen aus GTA V (deutsch). Schreib den Untertitel exakt ab und nenne die Farbe des
        Sprechernamens bzw. Textes, falls farbig. Antworte als JSON. Ist kein Dialog-Untertitel zu sehen (nur Hinweise,
        Menüs, Tastenbelegungen), setz text auf einen leeren String.
        """;

    private static readonly Dictionary<string, JsonElement> Schema = new()
    {
        ["type"] = JsonSerializer.SerializeToElement("object"),
        ["properties"] = JsonSerializer.SerializeToElement(new
        {
            text = new { type = "string" },
            colour = new { type = "string", @enum = new[] { "weiss", "gruen", "blau", "orange", "andere" } },
        }),
        ["required"] = JsonSerializer.SerializeToElement(new[] { "text", "colour" }),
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
                var line = await Read(await File.ReadAllBytesAsync(crop, stop), stop);
                if (line is null || line.Value.Text.Length < 2 || line.Value.Text == _last) continue;
                _last = line.Value.Text;
                var who = line.Value.Colour switch
                {
                    "gruen" => "Franklin", "blau" => "Michael", "orange" => "Trevor", _ => "andere Figur",
                };
                var s = mod.LastState;
                var entry = new JsonObject
                {
                    ["at"] = DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"),
                    ["speaker"] = who,
                    ["text"] = line.Value.Text,
                    ["mission"] = (bool?)s?["flags"]?["mission"] == true,
                    ["area"] = (string?)s?["world"]?["area"],
                    ["character"] = (string?)s?["player"]?["character"],
                };
                await File.AppendAllTextAsync(path, entry.ToJsonString(new JsonSerializerOptions
                    { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping }) + "\n", stop);
            }
            catch (Exception e) when (e is not OperationCanceledException) { Console.WriteLine($"[dialog] {e.GetType().Name}: {e.Message}"); }
        }
    }

    private async Task<bool> NewSubtitle(string crop)
    {
        using var p = Process.Start(new ProcessStartInfo("python3", $"-I {helper} subtitle {crop}")
            { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false })!;
        await p.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(10));
        return p.ExitCode == 0;
    }

    private async Task<(string Text, string Colour)?> Read(byte[] jpeg, CancellationToken ct)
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
        return (doc.RootElement.GetProperty("text").GetString()?.Trim() ?? "", doc.RootElement.GetProperty("colour").GetString() ?? "andere");
    }
}
