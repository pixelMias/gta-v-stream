using System.Text.Json;
using System.Text.Json.Nodes;
using GtaStream.Studio.Player;

namespace GtaStream.Studio.Game;

/// <summary>
/// Viktor's learning journal: every failure, hang or takeover goes into incidents.jsonl (one JSON object per line)
/// with what he knew at that moment, so the logic can be improved from real play. Recorded: mission failed, died,
/// busted, stuck, failed command, a human taking over, fighting back, and standing still in a mission for 20 s.
/// </summary>
public sealed class IncidentLog(ModConnection mod, IGameAdapter game, string path, TimeProvider time)
{
    public PlayerAgent? Player { get; set; }
    private DateTimeOffset _stillSince = DateTimeOffset.MaxValue, _lastHang = DateTimeOffset.MinValue;

    public void Attach() => mod.Event += e =>
    {
        var what = e.Name switch
        {
            "mission_failed" => "Mission fehlgeschlagen",
            "died" => "gestorben",
            "busted" => "verhaftet",
            "stuck" => "steckt fest",
            "task_failed" => "Befehl gescheitert",
            "defending" => "wehrt sich",
            "mode_changed" when (string?)e.Data["reason"] == "input" => "Mensch hat übernommen",
            _ => null,
        };
        // While a human steers, failures are his (testing, trying things); only the takeover itself is Viktor's lesson.
        if (what is not null && (e.Name == "mode_changed" || (string?)mod.LastState?["mode"] != "copilot")) Write(what, e.Name, e.Data);
    };

    /// <summary>Once a second: a mission running, the AI driving, but the figure not moving for 20 s.</summary>
    public async Task RunForever(CancellationToken stop)
    {
        while (!stop.IsCancellationRequested)
        {
            try { await Task.Delay(TimeSpan.FromSeconds(1), time, stop); } catch (OperationCanceledException) { return; }
            var s = game.State;
            var mission = (bool?)mod.State?["flags"]?["mission"] == true;
            var now = time.GetUtcNow();
            if (!s.Connected || !mission || s.Mode != "autopilot" || s.Cutscene || s.Loading || s.SpeedKmh > 3)
            {
                _stillSince = DateTimeOffset.MaxValue;
                continue;
            }
            if (_stillSince == DateTimeOffset.MaxValue) _stillSince = now;
            if (now - _stillSince >= TimeSpan.FromSeconds(20) && now - _lastHang >= TimeSpan.FromMinutes(2))
            {
                _lastHang = now;
                Write("Hänger: Mission läuft, KI fährt, Figur steht seit 20 s", "hang", []);
            }
        }
    }

    private void Write(string what, string name, JsonObject data)
    {
        var entry = new JsonObject
        {
            ["at"] = time.GetLocalNow().ToString("yyyy-MM-dd HH:mm:ss"),
            ["what"] = what,
            ["event"] = name,
            ["data"] = data.DeepClone(),
            ["mode"] = game.State.Mode,
            ["state"] = PlayerLimits.StateLine(mod.LastState),
            ["objective"] = mod.LastState?["objective"]?.DeepClone(),
            ["task"] = mod.LastState?["task"]?.DeepClone(),
            ["recent"] = new JsonArray((Player?.RecentEvents ?? []).Select(r => (JsonNode)r).ToArray()),
            ["lastDecision"] = Player?.LastDecision,
            // Link to decisions.jsonl, and whether the mod ran a command of Viktor's (else it played on its own or
            // followed the mission). tools/schuld.py decides from these who was to blame.
            ["decision"] = Player?.LastDecisionId,
            ["ownTask"] = Player?.RunningTaskId is { } own && (string?)mod.LastState?["task"]?["id"] == own,
            ["scene"] = Player?.Scene?.Line(),
        };
        try
        {
            lock (this) File.AppendAllText(path, entry.ToJsonString(new JsonSerializerOptions { Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping }) + "\n");
            Console.WriteLine($"[lernen] {what}");
        }
        catch (IOException e) { Console.WriteLine($"[lernen] Journal nicht schreibbar: {e.Message}"); }
    }
}
