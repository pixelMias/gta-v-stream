using GtaStream.Studio.Player;
using Xunit;

namespace GtaStream.Studio.Tests;

public class MissionNotesTests
{
    [Fact]
    public void Titles_from_the_screen_find_their_cheat_sheet()
    {
        var path = Path.Combine(Path.GetTempPath(), $"missions-{Guid.NewGuid():n}.json");
        File.WriteAllText(path, """
            [{"order":1,"name_en":"Franklin and Lamar","name_de":"Franklin und Lamar","steps":["Lamar folgen","Auto in die Garage"],"traps":["Originalauto behalten."]},
             {"order":2,"name_en":"Repossession","name_de":null,"steps":["Motorrad holen"],"traps":[]}]
            """);
        try
        {
            var notes = MissionNotes.Load(path);
            Assert.Equal(2, notes.Count);
            Assert.Contains("Originalauto behalten", notes.Find("Franklin und Lamar")!);
            Assert.Contains("Lamar folgen → Auto in die Garage", notes.Find("  franklin UND lamar ")!);
            Assert.NotNull(notes.Find("Repossession"));
            Assert.Null(notes.Find("Vinewood"));
            Assert.Equal(0, MissionNotes.Load("/nicht/da.json").Count);
        }
        finally { File.Delete(path); }
    }

    private sealed class SilentOutput : IPlayerOutput
    {
        public Task Thought(string? goal, string? thought) => Task.CompletedTask;
        public Task Speak(string text, double speed) => Task.CompletedTask;
    }

    [Fact]
    public async Task Cheat_sheet_survives_a_retry_and_a_studio_restart_but_not_a_new_mission()
    {
        var dir = Path.Combine(Path.GetTempPath(), $"notes-{Guid.NewGuid():n}");
        Directory.CreateDirectory(dir);
        var path = Path.Combine(dir, "missions.json");
        File.WriteAllText(path, """[{"name_de":"Komplikationen","name_en":"Complications","steps":["Gärtner ausschalten"],"traps":["Keine Schüsse."]}]""");
        var notesFile = Path.Combine(dir, "current.txt");
        var time = new Microsoft.Extensions.Time.Testing.FakeTimeProvider(DateTimeOffset.UtcNow);
        var mod = new GtaStream.Studio.Game.ModConnection(new Uri("ws://127.0.0.1:1/agent"), time);
        PlayerAgent Agent() => new(mod, new GtaStream.Studio.Game.GtaAdapter(mod), new RulePlayerBrain(new Random(1)), new SilentOutput(), time)
            { Notes = MissionNotes.Load(path), NotesFile = notesFile, Interval = TimeSpan.FromHours(1), QuietInterval = TimeSpan.FromHours(1) };
        void Raise(string name, System.Text.Json.Nodes.JsonObject? data = null) =>
            mod.Raise(new GtaStream.Studio.Game.ModEvent(name, data ?? [], time.GetUtcNow()));

        var agent = Agent();
        Raise("mission_started");
        Raise("mission_title", new() { ["name"] = "Komplikationen" });
        await agent.Step(CancellationToken.None);
        Assert.Contains("Gärtner", agent.CurrentNotes);

        // failed, retried from the checkpoint a minute later: no title on screen, the notes stay
        Raise("mission_ended");
        time.Advance(TimeSpan.FromMinutes(1));
        Raise("mission_started");
        await agent.Step(CancellationToken.None);
        Assert.Contains("Gärtner", agent.CurrentNotes);

        // the studio restarts mid-mission: the notes come back from the file
        var restarted = Agent();
        await restarted.Step(CancellationToken.None);
        Assert.Contains("Gärtner", restarted.CurrentNotes);

        // a different mission ten minutes later: notes gone until its title is read
        Raise("mission_ended");
        time.Advance(TimeSpan.FromMinutes(10));
        Raise("mission_started");
        await restarted.Step(CancellationToken.None);
        Assert.Null(restarted.CurrentNotes);
        Directory.Delete(dir, true);
    }
}
