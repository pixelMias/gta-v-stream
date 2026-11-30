using Anthropic;
using Anthropic.Models.Messages;
using GtaStream.Studio.Director;

namespace GtaStream.Studio.Vision;

/// <summary>Turns a screenshot into one short German sentence for the AI player's prompt.</summary>
public interface ISceneDescriber
{
    Task<string?> Describe(byte[] jpeg, CancellationToken ct);
}

/// <summary>Claude looks at the picture (concept: the game is the only truth, the picture only adds colour).</summary>
public sealed class ClaudeSceneDescriber(AnthropicClient client, string model) : ISceneDescriber
{
    private const string Prompt = """
        Das ist ein Bild aus GTA V, aufgenommen aus einem Live-Stream. Beschreibe in einem deutschen Satz mit höchstens
        150 Zeichen, was zu sehen ist: Ort (drinnen oder draußen), Personen, was gerade passiert. Ignoriere Einblendungen
        des Streams (Banner, Untertitel, Panels mit Ziel oder Gedanken) und die Spiel-Anzeigen (Karte, Lebensbalken).
        Nur was sicher zu sehen ist, nichts dazuerfinden. Antworte nur mit dem Satz.
        """;

    public async Task<string?> Describe(byte[] jpeg, CancellationToken ct)
    {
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
                        new ImageBlockParam { Source = new Base64ImageSource { Data = Convert.ToBase64String(jpeg), MediaType = MediaType.ImageJpeg } },
                        new TextBlockParam { Text = Prompt },
                    },
                },
            ],
        }, ct);
        CostMeter.Claude("bild", model, response);
        if (response.StopReason != "end_turn") return null;
        var text = string.Concat(response.Content.Select(b => b.Value).OfType<TextBlock>().Select(t => t.Text)).Trim();
        return SceneWatcher.Clean(text);
    }
}

/// <summary>
/// What Viktor "sees": a screenshot every 75 s (GTASTREAM_VISION_EVERY) and on big moments, at least 20 s apart, never
/// while the game is gone, paused, loading or in a cutscene. The newest sentence goes into the player's prompt while
/// it is fresh (2 min).
/// </summary>
public sealed class SceneWatcher(IScreenshots screenshots, ISceneDescriber describer, IGameAdapter game, TimeProvider time)
{
    public TimeSpan Every { get; init; } = TimeSpan.FromSeconds(75);
    public TimeSpan MinGap { get; init; } = TimeSpan.FromSeconds(20);
    public TimeSpan MaxAge { get; init; } = TimeSpan.FromMinutes(2);

    private readonly SemaphoreSlim _busy = new(1, 1);
    private (string Text, DateTimeOffset At)? _latest;
    private DateTimeOffset _lastShot = DateTimeOffset.MinValue;

    /// <summary>"Bild vor 20 s: …" for the prompt, null if there is nothing fresh.</summary>
    public string? Line()
    {
        if (_latest is not { } l) return null;
        var age = time.GetUtcNow() - l.At;
        return age > MaxAge ? null : $"Auf dem Bildschirm (vor {Math.Max(1, (int)age.TotalSeconds)} s): {l.Text}";
    }

    public async Task RunForever(CancellationToken stop)
    {
        while (!stop.IsCancellationRequested)
        {
            if (time.GetUtcNow() - _lastShot >= Every) await Refresh(stop);
            try { await Task.Delay(TimeSpan.FromSeconds(1), time, stop); } catch (OperationCanceledException) { return; }
        }
    }

    /// <summary>A new look now, unless the last one is less than MinGap old. Returns when done or after the timeout.</summary>
    public async Task Refresh(CancellationToken ct, TimeSpan? timeout = null)
    {
        var s = game.State;
        if (!s.Connected || s.Paused || s.Cutscene || s.Loading || s.Mode == "pause") return;
        if (time.GetUtcNow() - _lastShot < MinGap) return;
        if (!await _busy.WaitAsync(0, ct)) return;
        try
        {
            _lastShot = time.GetUtcNow();
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(timeout ?? TimeSpan.FromSeconds(15));
            var jpeg = await screenshots.Take(cts.Token);
            if (jpeg is null) return;
            var text = await describer.Describe(jpeg, cts.Token);
            if (text is null) return;
            _latest = (text, time.GetUtcNow());
            Console.WriteLine($"[bild] {text}");
        }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested) { Console.WriteLine("[bild] Beschreibung zu langsam, übersprungen"); }
        catch (Exception e) when (e is not OperationCanceledException) { Console.WriteLine($"[bild] Fehler: {e.GetType().Name} {e.Message}"); }
        finally { _busy.Release(); }
    }

    /// <summary>One sentence, at most 160 characters, through the word filter; otherwise null.</summary>
    public static string? Clean(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        var t = text.Replace('\n', ' ').Trim().Trim('"');
        if (t.Length > 160) t = t[..159] + "…";
        return WordFilter.IsClean(t) ? t : null;
    }
}
