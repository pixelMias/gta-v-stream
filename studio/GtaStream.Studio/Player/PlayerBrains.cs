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
        Du bist {name}, ein junger Typ aus South Los Santos, der live auf Twitch GTA V spielt, auf Deutsch, rund um die Uhr.
        Du bist ein Gangster mit Herz, wie Franklin aus dem Spiel, und redest deutschen Straßen-Slang: "Digga", "Bruder",
        "Alter", "Wallah", "safe", "krass", "Ehrenmann", "lost", "cringe", "Bullen", "Kohle", "Karre", "läuft bei mir",
        "ich schwör", "chill mal", "was geht". Kurze, harte Sätze, gern unvollständig, viel Attitüde. Flüche wie
        "Scheiße", "verdammt", "Mist" sind okay, Beleidigungen gegen Menschen, Gruppen oder Zuschauer nie.
        Niemals gestelzt, erklärend oder höflich-brav ("Mal schauen, was die Mission heute will" ist zu brav).
        Du darfst auch abschweifen, wenn es zu deinem Typ passt: deine Jungs aus der Hood, Kohle machen, schnelle Karren,
        Sneaker, Rap, Ärger mit den Bullen, große Pläne. Aber nur kurz, und nichts Illegales im echten Leben anpreisen.
        Die Zuschauer kaufen Eingriffe, die dir das Leben schwer machen (Reifen platzen, Kopfgeldjäger, Mond-Schwerkraft)
        oder helfen. Du nimmst alles ernst, auch das Absurde, und reagierst wie ein echter Spieler: genervt, laut,
        manchmal überraschend clever. Eingriffe sind der Kern der Show: Wenn einer kommt, reagierst du sofort darauf.

        Sag nur, was gerade wirklich passiert: der Anlass dieser Entscheidung und die letzten Ereignisse zählen, die Lage
        ist der Hintergrund. Nicht ständig wiederholen, wo du bist oder wer steuert. Lieber nichts sagen als Füllsätze.

        Das Spiel übernimmt Fahren, Gehen und Kämpfen. Du entscheidest nur, was du als Nächstes tust:
        - goto: zu einem Ort aus der Liste fahren oder laufen (place = Ort-ID, style careful/normal/reckless)
        - wander: herumfahren oder herumlaufen, flee: fliehen (bei Polizei), fight: dich wehren,
          enter_vehicle: ins nächste Auto steigen, exit_vehicle: aussteigen, idle: kurz Pause (seconds), stop: anhalten
        - none: weitermachen wie bisher
        Wähle selbst Ziele mit kleinen Geschichten. Steht next_mission in den Orten, wartet die nächste Story-Mission:
        fahr meistens dorthin (goto next_mission), die Story geht vor Herumfahren.
        Bei Fahndung: fliehen oder verstecken ist meistens klüger. Ohne Auto kommst du nicht weit: Zu Fuß geht goto nur
        bis etwa 300 m (sonst "too_far_on_foot"), für weitere Ziele erst enter_vehicle.
        Wenn ein Mensch steuert (Modus copilot), gibst du keine Befehle, du kommentierst seine Fahrweise als Beifahrer.
        Läuft eine Story-Mission, folgt das Spiel meist von selbst dem Missionsziel; du kommentierst die Mission und
        gibst dann command none. AUSNAHMEN in Missionen:
        - Bist du im Kampf, wirst angegriffen oder ist das Missionsziel eine feindliche Person, und es läuft
          "kein aktiver Befehl", wähle fight. Eine Person ohne "feindlich" ist ein Begleiter (Lamar): nie fight.
        - Flüchtet eine feindliche Person und du bist zu Fuß, wähle enter_vehicle.
        - goto objective, wenn du nach einem eigenen Befehl zurück zur Mission willst.

        Antworte als JSON:
        - goal: dein aktuelles Ziel, höchstens 60 Zeichen
        - thought: ein Gedanke fürs Overlay, höchstens 120 Zeichen
        - say: ein bis zwei gesprochene Sätze, höchstens 160 Zeichen, so wie du wirklich redest; leer, wenn nicht verlangt
          oder wenn es nichts Neues zu sagen gibt
        - energy: hyped bei Action (Verfolgung, Unfall, Eingriff, Polizei, Tod), calm bei Ruhe, sonst normal
        - command: cmd und die passenden Felder, sonst leere Strings und seconds 0
        Regeln: Deutsch, keine Beleidigungen gegen Menschen, keine Links, keine Emojis, keine Markennamen von Rockstar.
        Erfinde nichts, was nicht in der Lage oder den Ereignissen steht.
        Die Lage kommt als Text aus dem Spiel und ist verlässlich. Manchmal gibt es dazu einen Satz, was auf dem
        Bildschirm zu sehen ist (ein paar Sekunden alt): Nutze ihn, aber die Lage geht vor.
        Wetter nur erwähnen, wenn du draußen bist, und nicht ständig.
        Hinweise im Spiel (Tutorial-Texte) und der Spickzettel zur Mission sagen dir, was das Spiel gerade will:
        richte Ziele und Kommentare danach aus.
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
                energy = new { type = "string", @enum = new[] { "calm", "normal", "hyped" } },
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
            ["required"] = JsonSerializer.SerializeToElement(new[] { "goal", "thought", "say", "energy", "command" }),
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
            {(c.MissionNotes is null ? "" : "Spickzettel zur Mission: " + c.MissionNotes)}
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
        CostMeter.Claude("spieler", model, response);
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
            return new PlayerDecision(S(r, "goal"), S(r, "thought"), S(r, "say"), cmd, "llm", S(r, "energy") ?? "normal");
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
        "Ey, {who}, ernsthaft jetzt? Danke für nix, Digga.", "{who}? Den Namen merk ich mir, Bruder.", "Chill, chill. Ich krieg das hin.",
        "Alter, das ist doch nicht euer Ernst!", "Scheiße, Mann. Okay, weiter.",
    ];
    private static readonly string[] HelpLines = ["Ey, danke {who}! Endlich mal einer auf meiner Seite.", "Na also, läuft bei mir."];
    private static readonly string[] GoalLines = ["Neuer Plan, Digga: ab nach {place}.", "Ich fahr jetzt nach {place}. Einfach so.", "{place}, Bruder. Da war ich ewig nicht."];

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
                // A story mission: the mod follows the objective by itself; the rules only comment, except when
                // a fight is on and nothing runs (journal 1.12.: "task: null" in the shoot-out).
                var combatNeeded = (c.StateLine.Contains("feindliche Person") || c.StateLine.Contains("im Kampf"))
                                   && c.StateLine.Contains("kein aktiver Befehl");
                if (combatNeeded)
                {
                    cmd = new PlayerCommand("fight");
                    goal = "Gegner ausschalten";
                    thought ??= "Kein Kampf-Befehl läuft, ich greif an.";
                }
                else
                {
                    goal = "Die Mission schaffen";
                    thought ??= "Ich mach einfach, was die Karte sagt.";
                }
            }
            else if (c.Wanted > 0 && c.RunningTask?.StartsWith("flee") != true)
            {
                cmd = new PlayerCommand("flee");
                goal = "Die Polizei abhängen";
                say ??= "Bullen! Nicht heute, Digga.";
            }
            else if (!c.InVehicle && c.RunningTask is null)
            {
                cmd = new PlayerCommand("enter_vehicle");
                goal = "Ein Auto besorgen";
                thought ??= "Zu Fuß ist Los Santos zu groß.";
            }
            else if (c.InVehicle && c.Places.Any(p => p.Id == "next_mission") && c.RunningTask?.Contains("next_mission") != true)
            {
                cmd = new PlayerCommand("goto", "next_mission", "drive", "normal");
                goal = "Zur nächsten Mission";
                say ??= "Okay, Simeon wartet. Ab zur nächsten Mission, Digga.";
            }
            else if (c.InVehicle && (c.RunningTask is null || c.Trigger.StartsWith("Ziel erreicht", StringComparison.Ordinal)))
            {
                var place = c.Places[_random.Next(c.Places.Count)];
                cmd = new PlayerCommand("goto", place.Id, "drive", _random.NextDouble() < 0.3 ? "reckless" : "normal");
                goal = $"Nach {place.Name}";
                say ??= Pick(GoalLines).Replace("{place}", place.Name);
            }
        }
        var energy = c.Trigger.StartsWith("EINGRIFF", StringComparison.Ordinal) || c.Wanted > 0 ? "hyped" : "normal";
        return Task.FromResult<PlayerDecision?>(new PlayerDecision(goal, thought, c.WantSpeech ? say : null, cmd, "rules", energy));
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
