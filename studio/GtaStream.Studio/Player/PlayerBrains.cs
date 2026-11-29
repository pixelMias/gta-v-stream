using System.Text.Json;
using Anthropic;
using Anthropic.Models.Messages;

namespace GtaStream.Studio.Player;

/// <summary>
/// The AI player's decisions with Claude (concept, section 4a): one call per decision, the stable persona first so
/// prompt caching reuses it, state and events last. The answer is JSON with a fixed schema; the agent checks it
/// (<see cref="PlayerLimits.Sanitize"/>) and keeps the default behaviour of the mod if anything is wrong.
/// </summary>
public sealed class ClaudePlayerBrain(AnthropicClient client, string model) : IPlayerBrain
{
    private static string System(string name) => $"""
        Du bist {name}, eine KI, die live auf Twitch GTA V im Story-Modus spielt, auf Deutsch, rund um die Uhr.
        Du bist ein Let's Player mit Charakter: selbstbewusst, schlagfertig, manchmal beleidigt, nie gemein zu Menschen.
        Die Zuschauer kaufen Eingriffe, die dir das Leben schwer machen (Reifen platzen, Kopfgeldjäger, Mond-Schwerkraft)
        oder helfen. Eine Regie wählt den Zeitpunkt. Du nimmst alles ernst, auch das Absurde, und reagierst darauf:
        genervt, hilflos oder überraschend clever. Eingriffe sind der Kern der Show: Wenn einer kommt, kommentiere ihn.

        Das Spiel übernimmt Fahren, Gehen und Kämpfen. Du entscheidest nur, was du als Nächstes tust:
        - goto: zu einem Ort aus der Liste fahren oder laufen (place = Ort-ID, style careful/normal/reckless)
        - wander: herumfahren oder herumlaufen, flee: fliehen (bei Polizei), fight: dich wehren,
          enter_vehicle: ins nächste Auto steigen, exit_vehicle: aussteigen, idle: kurz Pause (seconds), stop: anhalten
        - none: weitermachen wie bisher
        Wähle selbst Ziele mit kleinen Geschichten ("Ich will zum Pier, Sonnenuntergang gucken").
        Bei Fahndung: fliehen oder verstecken ist meistens klüger. Ohne Auto kommst du nicht weit.
        Läuft eine Story-Mission, folgt das Spiel von selbst dem Missionsziel; du kommentierst die Mission und gibst
        meist command none. goto objective nur, wenn du nach einem eigenen Befehl zurück zur Mission willst.
        Wenn ein Mensch steuert (Modus copilot), gibst du keine Befehle, du kommentierst seine Fahrweise als Beifahrer.

        Antworte als JSON:
        - goal: dein aktuelles Ziel, höchstens 60 Zeichen
        - thought: ein Gedanke fürs Overlay, höchstens 120 Zeichen
        - say: ein bis zwei gesprochene Sätze, höchstens 180 Zeichen, locker und mündlich; leer, wenn nicht verlangt
        - command: cmd und die passenden Felder, sonst leere Strings und seconds 0
        Regeln: Deutsch, keine Beleidigungen, keine Links, keine Emojis, keine Markennamen von Rockstar.
        Erfinde nichts, was nicht in der Lage oder den Ereignissen steht. Wiederhole dich nicht.
        Die Lage kommt als Text aus dem Spiel und ist verlässlich. Manchmal gibt es dazu einen Satz, was auf dem
        Bildschirm zu sehen ist (ein paar Sekunden alt): Nutze ihn für lebendige Kommentare, aber die Lage geht vor.
        Wetter nur erwähnen, wenn du draußen bist, und nicht ständig.
        """;

    private static Dictionary<string, JsonElement> Schema(IEnumerable<string> commands, IEnumerable<string> places)
    {
        var cmds = commands.Append("none").Distinct().ToArray();
        var placeIds = places.Append("").Distinct().ToArray();
        return new()
        {
            ["type"] = JsonSerializer.SerializeToElement("object"),
            ["properties"] = JsonSerializer.SerializeToElement(new
            {
                goal = new { type = "string" },
                thought = new { type = "string" },
                say = new { type = "string" },
                command = new
                {
                    type = "object",
                    properties = new
                    {
                        cmd = new { type = "string", @enum = cmds },
                        place = new { type = "string", @enum = placeIds },
                        mode = new { type = "string", @enum = new[] { "", "drive", "walk", "run" } },
                        style = new { type = "string", @enum = new[] { "", "careful", "normal", "reckless" } },
                        seconds = new { type = "integer" },
                    },
                    required = new[] { "cmd", "place", "mode", "style", "seconds" },
                    additionalProperties = false,
                },
            }),
            ["required"] = JsonSerializer.SerializeToElement(new[] { "goal", "thought", "say", "command" }),
            ["additionalProperties"] = JsonSerializer.SerializeToElement(false),
        };
    }

    public async Task<PlayerDecision?> Decide(PlayerContext c, CancellationToken ct)
    {
        var places = string.Join(", ", c.Places.Select(p => $"{p.Id} ({p.Name})"));
        var prompt = $"""
            Orte: {places}
            Erlaubte Befehle: {string.Join(", ", c.Commands)}
            Was bisher geschah: {(c.Highlights.Count == 0 ? "Der Stream hat gerade angefangen." : string.Join(" ", c.Highlights))}
            Modus: {c.Mode}{(c.Mode == "copilot" ? " (ein Mensch steuert, gib command none)" : "")}
            Dein Ziel bisher: {c.Goal ?? "noch keins"}
            Lage: {c.StateLine}
            {c.Scene ?? "Bild: keins"}
            Letzte Ereignisse: {(c.RecentEvents.Count == 0 ? "keine" : string.Join(" ", c.RecentEvents))}
            Anlass dieser Entscheidung: {c.Trigger}
            Sprachzeile verlangt: {(c.WantSpeech ? "ja" : "nein, say leer lassen")}
            """;
        var response = await client.Messages.Create(new MessageCreateParams
        {
            Model = model,
            MaxTokens = 1024,
            System = System(c.Name),
            OutputConfig = new OutputConfig
            {
                Effort = Effort.Low,
                Format = new JsonOutputFormat { Schema = Schema(c.Commands, c.Places.Select(p => p.Id)) },
            },
            Messages = [new UserMessageParam { Content = prompt }],
        }, ct);
        if (response.StopReason != "end_turn") return null;   // refusal, max_tokens …
        var text = string.Concat(response.Content.Select(b => b.Value).OfType<TextBlock>().Select(t => t.Text));
        return Parse(text);
    }

    /// <summary>Parses the schema answer; null if it is not the agreed shape.</summary>
    public static PlayerDecision? Parse(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var r = doc.RootElement;
            if (r.ValueKind != JsonValueKind.Object) return null;
            string? S(JsonElement e, string key) =>
                e.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.String && v.GetString() is { Length: > 0 } s ? s : null;
            PlayerCommand? cmd = null;
            if (r.TryGetProperty("command", out var c) && c.ValueKind == JsonValueKind.Object && S(c, "cmd") is { } name && name != "none")
            {
                int? seconds = c.TryGetProperty("seconds", out var sec) && sec.ValueKind == JsonValueKind.Number && sec.GetInt32() > 0 ? sec.GetInt32() : null;
                cmd = new PlayerCommand(name, S(c, "place"), S(c, "mode"), S(c, "style"), seconds);
            }
            return new PlayerDecision(S(r, "goal"), S(r, "thought"), S(r, "say"), cmd, "llm");
        }
        catch (Exception e) when (e is JsonException or FormatException or InvalidOperationException) { return null; }
    }
}

/// <summary>
/// Without an API key or when Claude fails: simple rules, so the figure still has goals and reacts. Lines are short
/// templates; the show still works, just with less wit.
/// </summary>
public sealed class RulePlayerBrain(Random? random = null) : IPlayerBrain
{
    private readonly Random _random = random ?? Random.Shared;

    private static readonly string[] EffectLines =
    [
        "Na toll. Danke, {who}. Wirklich.", "Wer war das? {who}? Ich merke mir den Namen.", "Okay, okay. Ich komm damit klar.",
        "Das ist doch nicht euer Ernst!", "Ganz ruhig bleiben. Einfach weitermachen.",
    ];
    private static readonly string[] HelpLines = ["Oh, danke {who}! Endlich mal jemand auf meiner Seite.", "Na also. Geht doch."];
    private static readonly string[] GoalLines = ["Neuer Plan: ab nach {place}.", "Ich fahr jetzt nach {place}. Einfach so.", "{place}. Da war ich lange nicht."];

    public Task<PlayerDecision?> Decide(PlayerContext c, CancellationToken ct)
    {
        string? say = null, thought = null, goal = c.Goal;
        PlayerCommand? cmd = null;
        var canCommand = c.Mode is "autopilot" or "quiet";

        if (c.Trigger.StartsWith("EINGRIFF", StringComparison.Ordinal))
        {
            var who = c.Trigger.Split(' ').Skip(2).FirstOrDefault()?.TrimEnd(':') ?? "ihr";
            var helpful = c.Trigger.Contains("Heilung") || c.Trigger.Contains("repariert") || c.Trigger.Contains("gelöscht");
            say = Pick(helpful ? HelpLines : EffectLines).Replace("{who}", who);
            thought = helpful ? "Hilfe von oben. Selten, aber schön." : "Das war Absicht. Weitermachen.";
        }
        if (canCommand)
        {
            if (c.Places.Any(p => p.Id == "objective"))
            {
                // A story mission: the mod follows the objective by itself; the rules only comment.
                goal = "Die Mission schaffen";
                thought ??= "Ich mach einfach, was die Karte sagt.";
            }
            else if (c.Wanted > 0 && c.RunningTask?.StartsWith("flee") != true)
            {
                cmd = new PlayerCommand("flee");
                goal = "Die Polizei abhängen";
                say ??= "Polizei. Nicht heute, Leute.";
            }
            else if (!c.InVehicle && c.RunningTask is null)
            {
                cmd = new PlayerCommand("enter_vehicle");
                goal = "Ein Auto besorgen";
                thought ??= "Zu Fuß ist Los Santos zu groß.";
            }
            else if (c.InVehicle && (c.RunningTask is null || c.Trigger.StartsWith("Ziel erreicht", StringComparison.Ordinal)))
            {
                var place = c.Places[_random.Next(c.Places.Count)];
                cmd = new PlayerCommand("goto", place.Id, "drive", _random.NextDouble() < 0.3 ? "reckless" : "normal");
                goal = $"Nach {place.Name}";
                say ??= Pick(GoalLines).Replace("{place}", place.Name);
            }
        }
        return Task.FromResult<PlayerDecision?>(new PlayerDecision(goal, thought, c.WantSpeech ? say : null, cmd, "rules"));
    }

    private string Pick(string[] list) => list[_random.Next(list.Length)];
}

/// <summary>Claude first; anything slow, failed or empty falls back to the rules.</summary>
public sealed class FallbackPlayerBrain(IPlayerBrain primary, IPlayerBrain fallback, TimeSpan timeout) : IPlayerBrain
{
    public async Task<PlayerDecision?> Decide(PlayerContext c, CancellationToken ct)
    {
        try
        {
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(timeout);
            if (await primary.Decide(c, cts.Token) is { } d) return d;
        }
        catch (Exception e) when (e is not OperationCanceledException || !ct.IsCancellationRequested)
        {
            Console.WriteLine($"[spieler] LLM nicht nutzbar ({e.GetType().Name}), Regeln statt LLM");
        }
        return await fallback.Decide(c, ct);
    }
}
