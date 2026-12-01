using System.Globalization;
using System.Text.Json.Nodes;
using GtaStream.Studio.Director;

namespace GtaStream.Studio.Player;

/// <summary>A high-level command for the mod (goto, wander …). Place, mode, style and seconds only where they fit.</summary>
public sealed record PlayerCommand(string Cmd, string? Place = null, string? Mode = null, string? Style = null, int? Seconds = null)
{
    public JsonObject ToArgs()
    {
        var o = new JsonObject();
        if (Place is not null) o["target"] = new JsonObject { ["place"] = Place };
        if (Mode is not null) o["mode"] = Mode;
        if (Style is not null) o["style"] = Style;
        if (Seconds is not null) o["seconds"] = Seconds;
        return o;
    }

    public override string ToString() => Cmd + (Place is null ? "" : $" {Place}") + (Style is null ? "" : $" ({Style})");
}

/// <summary>
/// One decision of the AI player (concept, section 4a): the goal for the overlay, a thought bubble, a line for the
/// voice, and optionally a command. Any part may be missing.
/// </summary>
public sealed record PlayerDecision(string? Goal, string? Thought, string? Say, PlayerCommand? Command, string Source, string Energy = "normal")
{
    /// <summary>Speaking rate for the voice: hyped lines come out faster, calm ones a little slower.</summary>
    public double Speed => Energy switch { "hyped" => 1.15, "calm" => 0.95, _ => 1.0 };
}

/// <summary>Everything the brain gets for one decision. Built by the agent from the mod's state and events.</summary>
public sealed record PlayerContext(
    string Name,
    string Mode,
    string StateLine,
    IReadOnlyList<string> RecentEvents,
    string Trigger,
    string? Goal,
    string? RunningTask,
    IReadOnlyList<string> Highlights,
    IReadOnlyList<string> Commands,
    IReadOnlyList<(string Id, string Name)> Places,
    bool WantSpeech,
    bool InVehicle,
    int Wanted,
    string? Scene = null,
    string? MissionNotes = null);

public interface IPlayerBrain
{
    Task<PlayerDecision?> Decide(PlayerContext context, CancellationToken ct);
}

/// <summary>Where the AI player's side of the show goes: thought and goal in the overlay, its voice.</summary>
public interface IPlayerOutput
{
    Task Thought(string? goal, string? thought);
    /// <param name="speed">1 = normal, up to 1.2 when it gets wild.</param>
    Task Speak(string text, double speed);
}

public static class PlayerLimits
{
    public const int Goal = 80;
    public const int Thought = 140;
    public const int Say = 200;

    /// <summary>
    /// Keeps only what is allowed: known command and place, filtered and length-checked texts. The LLM never names
    /// natives or coordinates (concept, section 4), and a decision that breaks a rule loses that part only.
    /// </summary>
    public static PlayerDecision Sanitize(PlayerDecision d, PlayerContext c)
    {
        string? Text(string? s, int max) =>
            string.IsNullOrWhiteSpace(s) ? null : s.Trim() is var t && t.Length <= max && WordFilter.IsClean(t) ? t : null;
        PlayerCommand? cmd = d.Command;
        if (cmd is not null)
        {
            var ok = c.Commands.Contains(cmd.Cmd) && c.Mode is "autopilot" or "quiet";
            if (cmd.Cmd == "goto" && (cmd.Place is null || !c.Places.Any(p => p.Id == cmd.Place))) ok = false;
            if (cmd.Mode is not null and not ("drive" or "walk" or "run")) cmd = cmd with { Mode = null };
            if (cmd.Style is not null and not ("careful" or "normal" or "reckless")) cmd = cmd with { Style = null };
            if (cmd.Cmd != "goto") cmd = cmd with { Place = null };
            if (cmd.Seconds is { } s) cmd = cmd with { Seconds = Math.Clamp(s, 2, 60) };
            // Fighting makes sense when someone attacked, we are already in combat, or the objective is an enemy.
            var combat = c.RecentEvents.Any(e => e.Contains("greift dich an") || e.Contains("Du schlägst zurück"))
                         || c.StateLine.Contains("im Kampf") || c.StateLine.Contains("feindliche Person");
            // In a story mission the mod follows the objective; a flee or wander would lose Lamar and fail it.
            // Allowed there: back to the objective, a fight when there is one, a car to chase a fleeing enemy.
            if (c.Places.Any(p => p.Id == "objective") &&
                !((cmd.Cmd == "goto" && cmd.Place == "objective") || (cmd.Cmd == "fight" && combat) ||
                  (cmd.Cmd == "enter_vehicle" && !c.InVehicle && c.StateLine.Contains("feindliche Person")))) ok = false;
            // Journal 30.11.: getting out at the pier just to stand around ended in fights and deaths. In free roam he
            // stays in the car; missions get him out themselves.
            if (cmd.Cmd == "exit_vehicle" && !c.Places.Any(p => p.Id == "objective")) ok = false;
            // Night 29./30.11.: "fight" every minute with nobody around. Only when someone actually attacked.
            if (cmd.Cmd == "fight" && !combat) ok = false;
            if (!ok) cmd = null;
        }
        var energy = d.Energy is "calm" or "hyped" ? d.Energy : "normal";
        return new PlayerDecision(Text(d.Goal, Goal), Text(d.Thought, Thought), c.WantSpeech ? Text(d.Say, Say) : null, cmd, d.Source, energy);
    }

    /// <summary>The mod's state as one short German line for the prompt (few tokens, no coordinates).</summary>
    public static string StateLine(JsonObject? s)
    {
        if (s is null) return "Spiel nicht verbunden";
        var p = s["player"] as JsonObject ?? [];
        var v = s["vehicle"] as JsonObject;
        var w = s["world"] as JsonObject ?? [];
        var f = s["flags"] as JsonObject ?? [];
        var parts = new List<string>();
        var who = (string?)p["character"] is { } ch and not "other" ? CultureInfo.InvariantCulture.TextInfo.ToTitleCase(ch) : null;
        if (who is not null) parts.Add($"Figur {who}");
        if ((bool?)p["dead"] == true) parts.Add("tot, wartet auf Wiederbelebung");
        else if (v is not null)
        {
            var dmg = (double?)v["damage"] ?? 0;
            parts.Add($"im Auto ({(string?)v["model"] ?? "?"}{(dmg >= 0.2 ? $", {dmg * 100:0} % Schaden" : "")}), {(double?)p["speedKmh"] ?? 0:0} km/h");
        }
        else parts.Add($"zu Fuß, {(double?)p["speedKmh"] ?? 0:0} km/h");
        var place = string.Join(", ", new[] { (string?)w["street"], (string?)w["area"] }.Where(x => !string.IsNullOrEmpty(x)));
        if (place.Length > 0) parts.Add(place);
        var weather = (string?)w["weather"] switch
        {
            "rain" => "Regen", "thunder" => "Gewitter", "clear" or "extrasunny" => "klar", "clouds" or "overcast" => "bewölkt",
            "foggy" or "smog" => "Nebel", "snow" or "blizzard" or "snowlight" or "xmas" => "Schnee", _ => null,
        };
        // Inside a building the weather is outside: only the time, so the AI does not talk about snow in a bank vault.
        var indoors = (bool?)w["indoors"] == true;
        parts.Add(indoors ? $"drinnen in einem Gebäude, {(string?)w["time"]} Uhr"
            : weather is null ? $"{(string?)w["time"]} Uhr" : $"draußen, {(string?)w["time"]} Uhr, {weather}");
        var wanted = (int?)p["wanted"] ?? 0;
        if (wanted > 0) parts.Add($"Fahndung {wanted} Sterne");
        parts.Add($"Gesundheit {((double?)p["health"] ?? 1) * 100:0} %");
        if ((bool?)f["mission"] == true) parts.Add("Story-Mission läuft");
        if (s["nextMission"] is JsonObject nm)
            parts.Add($"Nächste Story-Mission wartet, {((double?)nm["distM"] ?? 0) / 1000:0.0} km entfernt");
        if (s["objective"] is JsonObject o)
        {
            var what = (string?)o["kind"] switch
            {
                "vehicle" => "ein Fahrzeug (blau markiert)",
                "person" => (bool?)o["hostile"] == true ? "eine feindliche Person" : "eine Person",
                _ => "ein Marker",
            };
            parts.Add($"Missionsziel: {what}, {((double?)o["distM"] ?? 0) / 1000:0.0} km entfernt{((bool?)o["route"] == true ? ", Route auf der Karte" : "")}");
        }
        if ((bool?)p["inCombat"] == true) parts.Add("im Kampf");
        if ((bool?)p["armed"] == true) parts.Add("bewaffnet");
        else if ((bool?)f["mission"] == true && (string?)(s["objective"] as JsonObject)?["kind"] == "person") parts.Add("unbewaffnet");
        if (s["effects"] is JsonArray { Count: > 0 } eff)
            parts.Add("aktive Eingriffe: " + string.Join(", ", eff.OfType<JsonObject>().Select(e => (string?)e["effect"])));
        if (s["task"] is JsonObject t)
            parts.Add($"laufender Befehl: {(string?)t["cmd"]}{((string?)t["place"] is { } pl ? $" nach {pl}" : "")}{((double?)t["distM"] is { } d ? $", noch {d / 1000:0.0} km" : "")}");
        else
            parts.Add("kein aktiver Befehl");
        return string.Join(". ", parts) + ".";
    }

    /// <summary>A mod event in German for the prompt, null for events that are not worth a word.</summary>
    public static string? Describe(string name, JsonObject d) => name switch
    {
        "died" => "Du bist gestorben.",
        "busted" => "Du wurdest verhaftet.",
        "wanted_changed" => (int?)d["to"] > (int?)d["from"] ? $"Fahndung steigt auf {(int?)d["to"]}." : (int?)d["to"] == 0 ? "Die Polizei hat dich verloren." : $"Fahndung sinkt auf {(int?)d["to"]}.",
        "low_health" => "Du bist schwer verletzt.",
        "attacked" => "Jemand greift dich an.",
        "defending" => "Du schlägst zurück.",
        "arrived" => $"Ziel erreicht{((string?)d["place"] is { } p ? $": {p}" : "")}.",
        "task_failed" => $"Befehl {(string?)d["cmd"]} gescheitert ({(string?)d["reason"]}).",
        // (a rejected goto comes back as "Befehl goto ging nicht (too_far_on_foot)": the prompt says to get a car first)
        "stuck" => "Du steckst fest.",
        "vehicle_entered" => $"Eingestiegen in {(string?)d["model"]}.",
        "vehicle_exited" => "Aus dem Auto raus.",
        "big_air" => $"Sprung mit dem Auto, {(double?)d["seconds"] ?? 0:0.0} s in der Luft.",
        "effect_started" => $"EINGRIFF von {WordFilter.SafeName((string?)d["viewer"] ?? "")}: {EffectName((string?)d["effect"])}{((int?)d["strength"] > 1 ? $" (×{(int?)d["strength"]})" : "")}.",
        "effect_ended" => $"Eingriff vorbei: {EffectName((string?)d["effect"])}.",
        "mode_changed" => (string?)d["mode"] switch
        {
            "copilot" => "Ein Mensch hat das Steuer übernommen. Du bist jetzt Beifahrer.",
            "autopilot" => "Du hast das Steuer wieder.",
            _ => "Regie-Pause.",
        },
        "mission_started" => "Eine Story-Mission hat begonnen.",
        "mission_ended" => "Die Story-Mission ist vorbei.",
        "character_switched" => $"Figurwechsel zu {(string?)d["character"]}.",
        "mission_failed" => "MISSION GESCHEITERT. Gleich geht's von vorn los.",
        "help_text" => $"Hinweis im Spiel: {(string?)d["text"]}",
        "objective_text" => $"Anweisung unten im Bild: {(string?)d["text"]}",
        "mission_title" => $"Mission gestartet: {(string?)d["name"]}.",
        "cutscene_skipped" => "Zwischensequenz übersprungen, die kennst du schon.",
        _ => null,
    };

    /// <summary>Events that trigger a decision right away instead of waiting for the timer.</summary>
    public static bool Urgent(string name) => name is "died" or "busted" or "mission_failed" or "help_text" or "objective_text" or "mission_title" or "wanted_changed" or "low_health" or "task_failed"
        or "stuck" or "effect_started" or "mode_changed" or "arrived" or "big_air" or "defending";

    /// <summary>German names of the catalog effects, so the AI reacts to "Reifen platzt", not to tyre_burst.</summary>
    public static string EffectName(string? id) => id switch
    {
        "weather_storm" => "Gewitter", "time_midnight" => "Mitternacht", "screen_trip" => "Drogenfilter", "confetti" => "Konfetti",
        "vehicle_pink" => "Auto pink lackiert", "name_banner" => "Name als Banner", "wanted_up" => "Fahndung +1",
        "tyre_burst" => "Reifen platzt", "engine_damage" => "Motorschaden", "drunk" => "betrunken", "emp" => "EMP, alle Motoren aus",
        "bounty_hunters" => "Kopfgeldjäger auf dich angesetzt", "rocket_boost" => "Raketen-Boost", "riot" => "Aufstand der Passanten",
        "ragdoll" => "du fällst einfach um", "blackout" => "Stadt-Blackout", "moon_gravity" => "Mond-Schwerkraft",
        "slow_motion" => "Zeitlupe", "tpose_anomaly" => "T-Pose-Anomalie mit Kloschüssel", "heal" => "Heilung",
        "vehicle_fix" => "Auto repariert", "wanted_clear" => "Fahndung gelöscht",
        null => "?", _ => id,
    };
}
