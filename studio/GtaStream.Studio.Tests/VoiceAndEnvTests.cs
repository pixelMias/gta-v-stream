using GtaStream.Studio;
using GtaStream.Studio.Voice;
using Microsoft.Extensions.Time.Testing;
using Xunit;

namespace GtaStream.Studio.Tests;

public class VoiceAndEnvTests
{
    private sealed class StubTts(string engine, bool fail = false) : ITts
    {
        public int Calls;
        public Task<Speech?> Speak(string text, Speaker speaker, CancellationToken ct, double speed = 1.0)
        {
            Calls++;
            if (fail) throw new HttpRequestException("down");
            return Task.FromResult<Speech?>(new Speech([1], "audio/mpeg", engine));
        }
    }

    private static FakeTimeProvider At(int hour)
    {
        var t = new FakeTimeProvider(new DateTimeOffset(2026, 11, 27, hour, 30, 0, TimeSpan.Zero));
        t.SetLocalTimeZone(TimeZoneInfo.Utc);
        return t;
    }

    [Fact]
    public async Task Premium_voice_only_in_premium_hours()
    {
        var premium = new StubTts("eleven");
        var local = new StubTts("piper");
        Assert.Equal("eleven", (await new HybridTts(premium, local, 18, 22, At(19)).Speak("x", Speaker.Showrunner, default))!.Engine);
        Assert.Equal("piper", (await new HybridTts(premium, local, 18, 22, At(12)).Speak("x", Speaker.Showrunner, default))!.Engine);
        Assert.Equal("piper", (await new HybridTts(premium, local, 18, 22, At(22)).Speak("x", Speaker.Showrunner, default))!.Engine);
    }

    [Fact]
    public async Task Hours_can_wrap_midnight_and_failure_falls_back()
    {
        Assert.True(new HybridTts(null, null, 22, 2, At(1)).PremiumNow());
        Assert.False(new HybridTts(null, null, 22, 2, At(3)).PremiumNow());
        var s = await new HybridTts(new StubTts("eleven", fail: true), new StubTts("piper"), 18, 22, At(20)).Speak("x", Speaker.Showrunner, default);
        Assert.Equal("piper", s!.Engine);
        Assert.Null(await new HybridTts(null, null, 18, 22, At(20)).Speak("x", Speaker.Showrunner, default));
    }

    [Fact]
    public void Voices_per_speaker_from_env()
    {
        var env = new Dictionary<string, string>
        {
            ["ELEVENLABS_VOICE_SHOWRUNNER"] = "qRoZc6L9lGz28v56j6JW", ["ELEVENLABS_VOICE_PLAYER"] = "PpcHIxoxBT0UzbNwXLgr",
            ["ELEVENLABS_VOICE_ID"] = "alt",
        };
        var v = ElevenLabsTts.VoicesFrom(k => env.GetValueOrDefault(k));
        Assert.Equal("qRoZc6L9lGz28v56j6JW", v[Speaker.Showrunner]);
        Assert.Equal("PpcHIxoxBT0UzbNwXLgr", v[Speaker.Player]);

        var old = ElevenLabsTts.VoicesFrom(k => k == "ELEVENLABS_VOICE_ID" ? "alt" : null);
        Assert.Equal("alt", old[Speaker.Showrunner]);
        Assert.False(old.ContainsKey(Speaker.Player));
    }

    [Fact]
    public async Task Speaker_without_voice_falls_back_to_local()
    {
        var eleven = new ElevenLabsTts(new HttpClient(), "key", new Dictionary<Speaker, string>(), "eleven_v3");
        Assert.Null(await eleven.Speak("x", Speaker.Player, default));
        var s = await new HybridTts(eleven, new StubTts("piper"), 18, 22, At(20)).Speak("x", Speaker.Player, default);
        Assert.Equal("piper", s!.Engine);
    }

    [Theory]
    [InlineData("eleven_v3", 0.3, 0.5)]
    [InlineData("eleven_v3", 0.2, 0.0)]
    [InlineData("eleven_v3", 0.8, 1.0)]
    [InlineData("eleven_flash_v2_5", 0.3, 0.3)]
    [InlineData("eleven_v4", 0.35, 0.35)]
    public void Stability_snaps_for_v3(string model, double given, double sent)
    {
        var body = ElevenLabsTts.Body("x", model, given);
        Assert.Equal(sent, ((Dictionary<string, object>)body["voice_settings"])["stability"]);
        Assert.False(ElevenLabsTts.Body("x", model, null).ContainsKey("voice_settings"));
    }

    [Theory]
    [InlineData("0.3", 0.3)]
    [InlineData(" 0,25 ", 0.25)]
    [InlineData("2", 1.0)]
    [InlineData("niedrig", null)]
    [InlineData(null, null)]
    public void Parse_stability(string? s, double? v) => Assert.Equal(v, ElevenLabsTts.ParseStability(s));

    [Theory]
    [InlineData("18-22", 18, 22)]
    [InlineData(" 20 - 23 ", 20, 23)]
    [InlineData("abends", 18, 22)]
    [InlineData(null, 18, 22)]
    public void Parse_hours(string? s, int from, int to) => Assert.Equal((from, to), HybridTts.ParseHours(s));

    [Fact]
    public void Env_file_parsing()
    {
        var parsed = EnvFile.Parse([
            "# Kommentar", "", "ANTHROPIC_API_KEY=", "export A=1", "B = \"zwei drei\"", "C='4'", "kaputt", "=x", "D=e=f",
        ]).ToList();
        Assert.Equal([("A", "1"), ("B", "zwei drei"), ("C", "4"), ("D", "e=f")], parsed);
    }

    [Fact]
    public void Env_file_does_not_override_existing_variables()
    {
        var dir = Directory.CreateTempSubdirectory();
        var sub = Directory.CreateDirectory(Path.Combine(dir.FullName, "a", "b"));
        File.WriteAllLines(Path.Combine(dir.FullName, ".env"), ["GTASTREAM_TEST_X=aus-datei", "GTASTREAM_TEST_Y=aus-datei"]);
        Environment.SetEnvironmentVariable("GTASTREAM_TEST_X", "gesetzt");
        try
        {
            Assert.Equal(Path.Combine(dir.FullName, ".env"), EnvFile.Load(sub.FullName));
            Assert.Equal("gesetzt", Environment.GetEnvironmentVariable("GTASTREAM_TEST_X"));
            Assert.Equal("aus-datei", Environment.GetEnvironmentVariable("GTASTREAM_TEST_Y"));
        }
        finally
        {
            Environment.SetEnvironmentVariable("GTASTREAM_TEST_X", null);
            Environment.SetEnvironmentVariable("GTASTREAM_TEST_Y", null);
            dir.Delete(true);
        }
    }
}
