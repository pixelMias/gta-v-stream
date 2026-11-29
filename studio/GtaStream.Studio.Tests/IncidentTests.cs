using System.Text.Json.Nodes;
using GtaStream.Studio.Game;
using Xunit;

namespace GtaStream.Studio.Tests;

public class IncidentTests
{
    [Fact]
    public void Failures_and_takeovers_land_in_the_journal_with_context()
    {
        var path = Path.Combine(Path.GetTempPath(), $"incidents-{Guid.NewGuid():n}.jsonl");
        try
        {
            var mod = new ModConnection(new Uri("ws://127.0.0.1:1/agent"));
            mod.Handle(new JsonObject { ["type"] = "state", ["body"] = new JsonObject
            {
                ["player"] = new JsonObject { ["speedKmh"] = 0.0, ["health"] = 0.5 },
                ["world"] = new JsonObject { ["time"] = "10:00" },
                ["flags"] = new JsonObject { ["mission"] = true },
                ["objective"] = new JsonObject { ["kind"] = "person", ["distM"] = 120.0 },
            } });
            var log = new IncidentLog(mod, new GtaAdapter(mod), path, TimeProvider.System);
            log.Attach();
            mod.Raise(new ModEvent("mission_failed", [], DateTimeOffset.UtcNow));
            mod.Raise(new ModEvent("mode_changed", new JsonObject { ["mode"] = "copilot", ["reason"] = "input" }, DateTimeOffset.UtcNow));
            mod.Raise(new ModEvent("mode_changed", new JsonObject { ["mode"] = "autopilot", ["reason"] = "hotkey" }, DateTimeOffset.UtcNow));
            mod.Raise(new ModEvent("vehicle_entered", [], DateTimeOffset.UtcNow));

            var lines = File.ReadAllLines(path);
            Assert.Equal(2, lines.Length);
            var first = JsonNode.Parse(lines[0])!;
            Assert.Equal("Mission fehlgeschlagen", (string?)first["what"]);
            Assert.Equal("person", (string?)first["objective"]?["kind"]);
            Assert.Contains("Story-Mission läuft", (string?)first["state"]);
            Assert.Equal("Mensch hat übernommen", (string?)JsonNode.Parse(lines[1])!["what"]);
        }
        finally { File.Delete(path); }
    }
}
