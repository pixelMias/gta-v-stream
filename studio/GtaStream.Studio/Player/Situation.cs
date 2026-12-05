using System.Text.Json.Nodes;

namespace GtaStream.Studio.Player;

/// <summary>
/// The decision-relevant part of the mod's state, structured (Entscheidungskern, section 3.1/4.1). Skill
/// preconditions read this instead of searching the German state line for words. No coordinates, no entity lists.
/// </summary>
public sealed record Situation(
    string Mode,
    bool Dead = false,
    bool InVehicle = false,
    double SpeedKmh = 0,
    double VehicleDamage = 0,
    int HealthPct = 100,
    int Wanted = 0,
    bool Mission = false,
    string? ObjectiveKind = null,
    bool ObjectiveHostile = false,
    double? ObjectiveDistM = null,
    double? NextMissionDistM = null,
    bool InCombat = false,
    bool Armed = false,
    bool AttackedRecently = false,
    string? RunningTask = null,
    bool Stealth = false,
    bool ObjectiveArmed = true)
{
    /// <summary>The AI may send commands only in these modes (copilot = a human drives, pause = director pause).</summary>
    public bool CanCommand => Mode is "autopilot" or "quiet" && !Dead;

    /// <summary>Someone attacked, the figure fights, or the mission objective is an enemy.</summary>
    public bool Combat => AttackedRecently || InCombat || (ObjectiveKind == "person" && ObjectiveHostile);

    /// <summary>
    /// Builds the situation from the mod's state message. A story mission counts when the mod's flag says so or the
    /// map shows an objective. <paramref name="recentEvents"/> are the German event lines the agent remembers;
    /// <paramref name="runningTask"/> is only used without a mod state, otherwise the mod's own task counts.
    /// </summary>
    public static Situation From(JsonObject? s, string mode, IReadOnlyList<string> recentEvents, string? runningTask)
    {
        if (s is null) return new Situation(mode, RunningTask: runningTask);
        var p = s["player"] as JsonObject ?? [];
        var v = s["vehicle"] as JsonObject;
        var f = s["flags"] as JsonObject ?? [];
        var o = s["objective"] as JsonObject;
        var attacked = recentEvents.Any(e => e.Contains("greift dich an") || e.Contains("Du schlägst zurück"));
        return new Situation(
            mode,
            Dead: (bool?)p["dead"] == true,
            InVehicle: v is not null || (bool?)p["inVehicle"] == true,
            SpeedKmh: (double?)p["speedKmh"] ?? 0,
            VehicleDamage: (double?)v?["damage"] ?? 0,
            HealthPct: (int)Math.Round(((double?)p["health"] ?? 1) * 100),
            Wanted: (int?)p["wanted"] ?? 0,
            Mission: (bool?)f["mission"] == true || o is not null,
            ObjectiveKind: (string?)o?["kind"],
            ObjectiveHostile: (bool?)o?["hostile"] == true,
            ObjectiveDistM: (double?)o?["distM"],
            NextMissionDistM: (double?)(s["nextMission"] as JsonObject)?["distM"],
            InCombat: (bool?)p["inCombat"] == true,
            Armed: (bool?)p["armed"] == true,
            AttackedRecently: attacked,
            // The mod sneaks up on an unarmed target or the game asked to sneak (player.stealth, 5.12.).
            Stealth: (bool?)p["stealth"] == true,
            // Older mods do not send objective.armed: then count the target as armed, as before.
            ObjectiveArmed: (bool?)o?["armed"] != false,
            // The mod's task, as the state line shows it ("kein aktiver Befehl"): the agent may not have heard the end yet.
            RunningTask: s["task"] is JsonObject t ? $"{(string?)t["cmd"]}{((string?)t["place"] is { } pl ? $" {pl}" : "")}" : null);
    }

    /// <summary>
    /// Few, coarse tags for finding lessons later (concept 3.1: too fine tags never match again). The mod reports no
    /// road type, so there is no road:* tag yet.
    /// </summary>
    public IReadOnlyList<string> Tags()
    {
        var tags = new List<string>
        {
            InVehicle ? "in_vehicle" : "on_foot",
            Wanted > 0 ? "wanted" : "not_wanted",
            Mission ? "mission" : "free_roam",
        };
        if (Wanted >= 3) tags.Add("wanted_high");
        if (HealthPct < 40) tags.Add("low_health");
        if (SpeedKmh > 60) tags.Add("fast");
        if (InVehicle && VehicleDamage > 0.6) tags.Add("vehicle_damaged");
        if (ObjectiveKind is { } kind) tags.Add($"objective:{kind}");
        if (Combat) tags.Add("enemy");
        if (Stealth) tags.Add("stealth");
        tags.Add(Armed ? "armed" : "unarmed");
        if (!Mission && NextMissionDistM is not null) tags.Add("goal:next_mission");
        return tags;
    }
}
