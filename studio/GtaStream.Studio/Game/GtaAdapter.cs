using System.Text.Json.Nodes;

namespace GtaStream.Studio.Game;

/// <summary>
/// The real game behind <see cref="IGameAdapter"/>: GTA V with GtaStream.asi, over <see cref="ModConnection"/>.
/// Capabilities come from the mod's hello, the state from its snapshot twice a second. In the night hours
/// (GTASTREAM_QUIET_HOURS) the autopilot reports as "quiet": the AI decides and speaks less.
/// </summary>
public sealed class GtaAdapter(ModConnection mod, Func<bool>? quietNow = null) : IGameAdapter
{
    public string Game => "gtav";

    public IReadOnlySet<string> Capabilities => mod.Hello?.Effects ?? (IReadOnlySet<string>)new HashSet<string>();

    public GameState State => Map(mod.State, mod.IsConnected, quietNow?.Invoke() ?? false);

    public static GameState Map(JsonObject? s, bool connected, bool quiet)
    {
        if (s is null || !connected) return new GameState(false, false, 0, false, false, "pause");
        var p = s["player"] as JsonObject ?? [];
        var f = s["flags"] as JsonObject ?? [];
        var mode = (string?)s["mode"] ?? "autopilot";
        if (mode == "autopilot" && quiet) mode = "quiet";
        var dead = (bool?)p["dead"] ?? false;
        return new GameState(
            Connected: true,
            InVehicle: (bool?)p["inVehicle"] ?? false,
            WantedLevel: (int?)p["wanted"] ?? 0,
            Cutscene: (bool?)f["cutscene"] ?? false,
            Paused: (bool?)f["paused"] ?? false,
            Mode: mode,
            SpeedKmh: (double?)p["speedKmh"] ?? 0,
            HealthPct: (int)Math.Round(((double?)p["health"] ?? 1) * 100),
            MissionActive: (bool?)f["mission"] ?? false,
            Loading: ((bool?)f["loading"] ?? false) || dead);
    }

    public string? Check(string effectId)
    {
        var s = State;
        if (!s.Connected) return "game_offline";
        if (mod.Hello?.Requires.TryGetValue(effectId, out var needs) == true && needs.Contains("in_vehicle") && !s.InVehicle)
            return "not_in_vehicle";
        return null;
    }

    public async Task<EffectOutcome> Run(string effectId, int durationSec, int strength, string viewer, CancellationToken ct)
    {
        var outcome = await mod.Command("effect.start", new JsonObject
        {
            ["effect"] = effectId, ["strength"] = strength, ["durationMs"] = durationSec * 1000, ["viewer"] = viewer,
        }, TimeSpan.FromSeconds(5), TimeSpan.FromSeconds(10), ct);
        if (!outcome.Accepted) Console.WriteLine($"[spiel] {effectId} abgelehnt: {outcome.Reason}");
        return outcome.Accepted && outcome.Status == "done" ? new EffectOutcome(true) : new EffectOutcome(false, outcome.Reason ?? outcome.Status);
    }

    public async Task StopAll()
    {
        var outcome = await mod.Command("effect.stop_all", null, TimeSpan.FromSeconds(3), TimeSpan.FromSeconds(5), CancellationToken.None);
        Console.WriteLine($"[spiel] Notabschaltung: {(outcome.Accepted ? "alle Effekte aus" : $"Mod antwortet nicht ({outcome.Reason})")}");
    }

    /// <summary>"1-9" → between 1:00 and 9:00 local time; empty or unreadable → never quiet.</summary>
    public static Func<bool> QuietHours(string? spec, TimeProvider time)
    {
        var parts = (spec ?? "").Split('-', StringSplitOptions.TrimEntries);
        if (parts.Length != 2 || !int.TryParse(parts[0], out var from) || !int.TryParse(parts[1], out var to) ||
            from is < 0 or > 24 || to is < 0 or > 24 || from == to)
            return () => false;
        return () =>
        {
            var h = time.GetLocalNow().Hour;
            return from < to ? h >= from && h < to : h >= from || h < to;
        };
    }
}
