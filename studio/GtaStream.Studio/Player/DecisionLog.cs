using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace GtaStream.Studio.Player;

/// <summary>
/// Every decision of the AI player as one line in decisions.jsonl (Entscheidungskern, section 4.2): situation, tags,
/// the options he could see, what he chose and from where (llm, rules …), and whether the mod took the command.
/// The outcome follows later as its own line ({"type":"outcome","of":id,…}) when the command ends, so the file is
/// only ever appended to. The learning journal (incidents.jsonl) points here with "decision": id.
/// tools/schuld.py joins both and counts whether a failure came from the decision, the skill or the environment.
/// </summary>
public sealed class DecisionLog(string path, TimeProvider time)
{
    private static readonly JsonSerializerOptions Json = new() { Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
    private int _count;
    private readonly string _run = time.GetLocalNow().ToString("MMddHHmmss");

    public string Path => path;

    /// <summary>A new id, unique across studio restarts (start time of this run plus a counter).</summary>
    public string NextId() => $"d-{_run}-{Interlocked.Increment(ref _count)}";

    public void Decision(string id, JsonObject body)
    {
        var entry = new JsonObject { ["type"] = "decision", ["id"] = id, ["at"] = Now() };
        foreach (var (key, value) in body) entry[key] = value?.DeepClone();
        Append(entry);
    }

    /// <summary>How the command of a decision ended: done, failed, cancelled, replaced (mod) or rejected (no ack).</summary>
    public void Outcome(string decisionId, string status, string? reason) =>
        Append(new JsonObject { ["type"] = "outcome", ["of"] = decisionId, ["at"] = Now(), ["status"] = status, ["reason"] = reason });

    private string Now() => time.GetLocalNow().ToString("yyyy-MM-dd HH:mm:ss");

    private void Append(JsonObject entry)
    {
        try { lock (this) File.AppendAllText(path, entry.ToJsonString(Json) + "\n"); }
        catch (IOException e) { Console.WriteLine($"[spieler] Entscheidungslog nicht schreibbar: {e.Message}"); }
    }

    /// <summary>The situation without the fields that only repeat others, for the log line.</summary>
    public static JsonObject Describe(Situation s) => new()
    {
        ["mode"] = s.Mode,
        ["dead"] = s.Dead,
        ["inVehicle"] = s.InVehicle,
        ["speedKmh"] = Math.Round(s.SpeedKmh),
        ["vehicleDamage"] = Math.Round(s.VehicleDamage, 2),
        ["healthPct"] = s.HealthPct,
        ["wanted"] = s.Wanted,
        ["mission"] = s.Mission,
        ["objectiveKind"] = s.ObjectiveKind,
        ["objectiveHostile"] = s.ObjectiveHostile,
        ["objectiveArmed"] = s.ObjectiveArmed,
        ["objectiveDistM"] = s.ObjectiveDistM is { } o ? Math.Round(o) : null,
        ["nextMissionDistM"] = s.NextMissionDistM is { } n ? Math.Round(n) : null,
        ["inCombat"] = s.InCombat,
        ["armed"] = s.Armed,
        ["attackedRecently"] = s.AttackedRecently,
        ["stealth"] = s.Stealth,
        ["runningTask"] = s.RunningTask,
    };

    public static JsonObject? Describe(PlayerCommand? c) => c is null ? null : new JsonObject
    {
        ["cmd"] = c.Cmd, ["place"] = c.Place, ["mode"] = c.Mode, ["style"] = c.Style, ["seconds"] = c.Seconds,
    };
}
