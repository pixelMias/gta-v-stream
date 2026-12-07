using GtaStream.Studio;
using GtaStream.Studio.Vision;
using Microsoft.Extensions.Time.Testing;
using Xunit;

namespace GtaStream.Studio.Tests;

public class VisionTests
{
    private sealed class Shots : IScreenshots
    {
        public int Taken;
        public Task<byte[]?> Take(CancellationToken ct) { Taken++; return Task.FromResult<byte[]?>([1, 2, 3]); }
    }

    private sealed class Describer(string? text) : ISceneDescriber
    {
        public Task<string?> Describe(byte[] jpeg, CancellationToken ct) => Task.FromResult(text);
    }

    private sealed class StubGame(GameState state) : IGameAdapter
    {
        public GameState Current { get; set; } = state;
        public string Game => "test";
        public IReadOnlySet<string> Capabilities { get; } = new HashSet<string>();
        public GameState State => Current;
        public string? Check(string effectId) => null;
        public Task<EffectOutcome> Run(string effectId, int durationSec, int strength, string viewer, CancellationToken ct) => Task.FromResult(new EffectOutcome(true));
        public Task StopAll() => Task.CompletedTask;
    }

    private static readonly GameState Playing = new(true, false, 0, false, false, "autopilot");

    [Fact]
    public void Obs_auth_matches_the_obs_websocket_5_recipe()
    {
        // Reference computed with Python: base64(sha256(base64(sha256(password + salt)) + challenge)).
        Assert.Equal("CncT6cCq9gBIPALlHYfd4yhfYBcg3+X4gRlHFl+E+nY=", ObsScreenshots.AuthString("geheim", "salz", "challenge"));
    }

    [Fact]
    public async Task Looks_at_most_every_20_seconds_and_forgets_after_2_minutes()
    {
        var time = new FakeTimeProvider(DateTimeOffset.Parse("2026-11-29T16:00:00Z"));
        var shots = new Shots();
        var watcher = new SceneWatcher(shots, new Describer("Bankfiliale, maskierte Männer, Geiseln am Boden."), new StubGame(Playing), time);
        Assert.Null(watcher.Line());

        await watcher.Refresh(default);
        Assert.Equal(1, shots.Taken);
        time.Advance(TimeSpan.FromSeconds(10));
        Assert.Equal("Auf dem Bildschirm (vor 10 s): Bankfiliale, maskierte Männer, Geiseln am Boden.", watcher.Line());

        await watcher.Refresh(default);   // too soon
        Assert.Equal(1, shots.Taken);
        time.Advance(TimeSpan.FromSeconds(15));
        await watcher.Refresh(default);
        Assert.Equal(2, shots.Taken);

        time.Advance(TimeSpan.FromMinutes(3));
        Assert.Null(watcher.Line());
    }

    [Fact]
    public async Task No_screenshot_in_cutscenes_pause_or_without_game()
    {
        var time = new FakeTimeProvider();
        var shots = new Shots();
        var game = new StubGame(Playing with { Cutscene = true });
        var watcher = new SceneWatcher(shots, new Describer("x"), game, time);
        await watcher.Refresh(default);
        game.Current = Playing with { Mode = "pause" };
        await watcher.Refresh(default);
        game.Current = Playing with { Connected = false };
        await watcher.Refresh(default);
        Assert.Equal(0, shots.Taken);
    }

    [Fact]
    public void Descriptions_are_cut_and_filtered()
    {
        Assert.Equal("Ein Auto.", SceneWatcher.Clean("\"Ein Auto.\"\n"));
        Assert.Equal(160, SceneWatcher.Clean(new string('a', 300))!.Length);
        Assert.Null(SceneWatcher.Clean("Werbung auf www.spam.de"));
        Assert.Null(SceneWatcher.Clean("  "));
    }

    [Fact]
    public void HelpBoxClimbHintGoesToTheMod()
    {
        Assert.Equal("climb", ScreenReader.HelpAction("Drücke [Leertaste] um über das Auto auf das Dach zu klettern, und das Fenster zu erreichen."));
        Assert.Equal("sneak", ScreenReader.HelpAction("Vermeide es, die Bewohner zu alarmieren."));
        Assert.Equal("detach", ScreenReader.HelpAction("Halte [H] gedrückt, um das Fahrzeug abzusetzen."));
        Assert.Equal("takedown", ScreenReader.HelpAction("Wenn du unbewaffnet bist, schleiche dich von hinten an einen Gegner an, während du [Maus] gedrückt hältst. Drücke dann [R], um ihn bewusstlos zu schlagen."));
        Assert.Null(ScreenReader.HelpAction("Das abgeschleppte Fahrzeug sollte bald abgekoppelt werden."));
        Assert.Null(ScreenReader.HelpAction("Wenn du unbewaffnet bist, schleiche dich von hinten an einen Gegner an."));
    }

    [Fact]
    public void Help_text_is_cleaned_so_the_same_hint_is_not_new_again()
    {
        const string plain = "Wenn du den Schleichmodus einsetzt und jemanden lautlos ausschaltest, verbessert das deinen \"Schleichen\"-Wert.";
        Assert.Equal(plain, GtaStream.Studio.Vision.ScreenReader.CleanHelp(plain));
        Assert.Equal(plain, GtaStream.Studio.Vision.ScreenReader.CleanHelp(plain.Replace(" und ", "\nund ").Replace(" das ", "\n das ")));
        Assert.Equal(plain, GtaStream.Studio.Vision.ScreenReader.CleanHelp(
            "Der Text im Kasten oben links lautet:\n\n" + plain + "\n\nDas Bild zeigt allerdings keine GTA-V-Oberfläche, sondern eine Heckenlandschaft."));
        Assert.Null(GtaStream.Studio.Vision.ScreenReader.CleanHelp("Das Bild zeigt keinen Hilfe-Kasten."));
        Assert.Null(GtaStream.Studio.Vision.ScreenReader.CleanHelp(null));
    }
}
