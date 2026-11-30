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
}
