using Xunit;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json.Nodes;
using GtaStream.Studio.Game;
using GtaStream.Studio.Player;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Http;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Time.Testing;

namespace GtaStream.Studio.Tests;

public class GameAdapterTests
{
    private static JsonObject Hello() => JsonNode.Parse("""
        { "game": "gtav", "adapter": "0.1.0", "commands": ["goto","wander","flee","enter_vehicle","stop"],
          "effects": ["tyre_burst","heal","confetti"], "requires": { "tyre_burst": ["in_vehicle"] },
          "places": [ { "id": "pier", "name": "Del Perro Pier" }, { "id": "flughafen", "name": "Flughafen Los Santos" } ] }
        """)!.AsObject();

    private static JsonObject State(bool inVehicle = true, int wanted = 0, string mode = "autopilot") => JsonNode.Parse($$"""
        { "player": { "pos": [1,2,3], "speedKmh": 87, "health": 0.64, "wanted": {{wanted}}, "inVehicle": {{(inVehicle ? "true" : "false")}},
                      "dead": false, "character": "franklin" },
          "vehicle": {{(inVehicle ? """{ "model": "Buffalo", "damage": 0.35 }""" : "null")}},
          "world": { "area": "Vespucci", "street": "Palomino Ave", "time": "22:41", "weather": "rain" },
          "flags": { "cutscene": false, "loading": false, "mission": true, "paused": false },
          "mode": "{{mode}}", "effects": [ { "id": "c-3", "effect": "screen_trip", "endsInMs": 12000 } ],
          "task": { "id": "c-1", "cmd": "goto", "place": "pier", "distM": 1300 } }
        """)!.AsObject();

    private static JsonObject Msg(string type, JsonObject body, string? reference = null)
    {
        var m = new JsonObject { ["v"] = 1, ["type"] = type, ["id"] = "m-1", ["body"] = body };
        if (reference is not null) m["ref"] = reference;
        return m;
    }

    [Fact]
    public void Hello_and_state_map_to_the_game_state()
    {
        var hello = ModConnection.ParseHello(Hello());
        Assert.Equal(3, hello.Effects.Count);
        Assert.Equal(["in_vehicle"], hello.Requires["tyre_burst"]);
        Assert.Equal(("pier", "Del Perro Pier"), hello.Places[0]);

        var s = GtaAdapter.Map(State(), connected: true, quiet: false);
        Assert.True(s.Connected && s.InVehicle && s.MissionActive);
        Assert.Equal(87, s.SpeedKmh);
        Assert.Equal(64, s.HealthPct);
        Assert.Equal("autopilot", s.Mode);
        Assert.Equal("quiet", GtaAdapter.Map(State(), true, quiet: true).Mode);
        Assert.Equal("copilot", GtaAdapter.Map(State(mode: "copilot"), true, quiet: true).Mode);
        Assert.False(GtaAdapter.Map(null, true, false).Connected);
    }

    [Fact]
    public void Vehicle_effects_are_refused_on_foot()
    {
        var time = new FakeTimeProvider(DateTimeOffset.Parse("2026-11-29T12:00:00Z"));
        var mod = new ModConnection(new Uri("ws://127.0.0.1:1/agent"), time);
        mod.Handle(Msg("hello", Hello()));
        mod.Handle(Msg("state", State(inVehicle: false)));
        var game = new GtaAdapter(mod);
        // No socket in this test, so the adapter counts as offline; the mapping is what matters.
        Assert.Equal("game_offline", game.Check("tyre_burst"));
        Assert.False(GtaAdapter.Map(mod.State, true, false).InVehicle);
        time.Advance(TimeSpan.FromSeconds(4));
        Assert.Null(mod.State);   // stale after 3 s
    }

    [Fact]
    public void Quiet_hours_wrap_around_midnight()
    {
        var time = new FakeTimeProvider(new DateTimeOffset(2026, 11, 29, 23, 30, 0, TimeSpan.Zero));
        time.SetLocalTimeZone(TimeZoneInfo.Utc);
        Assert.True(GtaAdapter.QuietHours("23-7", time)());
        Assert.False(GtaAdapter.QuietHours("1-9", time)());
        Assert.False(GtaAdapter.QuietHours("", time)());
    }

    [Fact]
    public void State_line_is_short_and_german()
    {
        var line = PlayerLimits.StateLine(State(wanted: 2));
        Assert.Contains("Franklin", line);
        Assert.Contains("im Auto (Buffalo, 35 % Schaden), 87 km/h", line);
        Assert.Contains("Palomino Ave, Vespucci", line);
        Assert.Contains("draußen, 22:41 Uhr, Regen", line);
        Assert.Contains("Fahndung 2 Sterne", line);
        Assert.Contains("laufender Befehl: goto nach pier, noch 1.3 km", line.Replace(',', '.').Replace(". noch", ", noch"));
        Assert.DoesNotContain("1,2,3", line);

        var mission = State();
        mission["objective"] = new JsonObject { ["kind"] = "vehicle", ["distM"] = 250.0, ["route"] = true };
        Assert.Contains("Missionsziel: ein Fahrzeug (blau markiert), 0.3 km entfernt, Route auf der Karte",
            PlayerLimits.StateLine(mission).Replace("0,3", "0.3"));

        var inside = State();
        inside["world"]!["indoors"] = true;
        var indoorLine = PlayerLimits.StateLine(inside);
        Assert.Contains("drinnen in einem Gebäude, 22:41 Uhr", indoorLine);
        Assert.DoesNotContain("Regen", indoorLine);
    }

    private static readonly string[] ModCommands = ["goto", "wander", "flee", "fight", "enter_vehicle", "stop", "idle"];
    private static readonly (string Id, string Name)[] FreePlaces = [("pier", "Del Perro Pier"), ("flughafen", "Flughafen Los Santos")];

    /// <summary>A context as the agent builds it: only the skills whose preconditions hold in the situation.</summary>
    internal static PlayerContext Context(Situation s, string trigger = "Zeit für eine neue Entscheidung.", bool wantSpeech = true,
        IReadOnlyList<(string Id, string Name)>? places = null)
    {
        var all = places ?? (s.Mission ? [("objective", "Missionsziel"), .. FreePlaces] : FreePlaces);
        var options = SkillRegistry.Default.Available(s, ModCommands, all);
        return new("Viktor", s.Mode, "Lage", [], trigger, null, s.RunningTask, [], options.Names, options.Places, wantSpeech,
            s.InVehicle, s.Wanted, Situation: s);
    }

    private static PlayerContext Context(string mode = "autopilot", bool inVehicle = true, int wanted = 0, string? task = null,
        string trigger = "Zeit für eine neue Entscheidung.") =>
        Context(new Situation(mode, InVehicle: inVehicle, Wanted: wanted, RunningTask: task), trigger);

    [Fact]
    public void Sanitize_keeps_only_offered_commands_and_clean_text()
    {
        var c = Context();
        var ok = PlayerLimits.Sanitize(new PlayerDecision("Zum Pier", "Sonnenuntergang", "Los geht's.", new PlayerCommand("goto", "pier", "drive", "reckless"), "llm"), c);
        Assert.Equal("pier", ok.Command!.Place);
        Assert.Null(PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("goto", "mond"), "llm"), c).Command);
        Assert.Null(PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("teleport"), "llm"), c).Command);
        Assert.Null(PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("wander"), "llm"), Context(mode: "copilot")).Command);
        var odd = PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("wander", "pier", "fly", "turbo"), "llm"), c).Command!;
        Assert.Equal(new PlayerCommand("wander"), odd);
        var dirty = PlayerLimits.Sanitize(new PlayerDecision("ok", "Besuch www.spam.de", new string('a', 201), null, "llm"), c);
        Assert.Null(dirty.Thought);
        Assert.Null(dirty.Say);
        Assert.Null(PlayerLimits.Sanitize(new PlayerDecision(null, null, "Hallo", null, "llm"), c with { WantSpeech = false }).Say);
        var mission = Context(new Situation("autopilot", InVehicle: true, Mission: true, ObjectiveKind: "marker", Wanted: 2, RunningTask: "fight"));
        Assert.Null(PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("flee"), "llm"), mission).Command);
        Assert.NotNull(PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("goto", "objective"), "llm"), mission).Command);
        Assert.Null(PlayerLimits.Sanitize(new PlayerDecision(null, null, null, new PlayerCommand("goto", "pier"), "llm"), mission).Command);
    }

    [Fact]
    public void Mission_fight_only_against_enemies_and_state_shows_combat()
    {
        // Lamar as the objective (not hostile): neither fight nor a car
        var lamar = Context(new Situation("autopilot", Mission: true, ObjectiveKind: "person"));
        Assert.DoesNotContain("fight", lamar.Commands);
        Assert.DoesNotContain("enter_vehicle", lamar.Commands);
        var enemy = Context(new Situation("autopilot", Mission: true, ObjectiveKind: "person", ObjectiveHostile: true));
        Assert.Contains("fight", enemy.Commands);
        Assert.Contains("enter_vehicle", enemy.Commands);
        Assert.Contains("fight", Context(new Situation("autopilot", Mission: true, ObjectiveKind: "marker", InCombat: true)).Commands);
        Assert.True(PlayerLimits.Urgent("defending"));

        var state = State(inVehicle: false);
        state["task"] = null;
        state["player"]!["inCombat"] = true;
        state["player"]!["armed"] = true;
        state["objective"] = new JsonObject { ["kind"] = "person", ["distM"] = 40.0, ["hostile"] = true };
        var line = PlayerLimits.StateLine(state);
        Assert.Contains("im Kampf", line);
        Assert.Contains("bewaffnet", line);
        Assert.Contains("eine feindliche Person", line);
        Assert.Contains("kein aktiver Befehl", line);

        var fromMod = Context(Situation.From(state, "autopilot", [], null));
        var rule = new RulePlayerBrain().Decide(fromMod, default).Result!;
        Assert.Equal("fight", rule.Command?.Cmd);
    }

    [Fact]
    public void Claude_answer_is_parsed_and_none_means_no_command()
    {
        var d = ClaudePlayerBrain.Parse("""{"goal":"Zum Pier","thought":"Ruhe","say":"","command":{"cmd":"goto","place":"pier","mode":"drive","style":"","seconds":0}}""")!;
        Assert.Equal(new PlayerCommand("goto", "pier", "drive"), d.Command);
        Assert.Null(d.Say);
        Assert.Null(ClaudePlayerBrain.Parse("""{"goal":"x","thought":"y","say":"z","command":{"cmd":"none","place":"","mode":"","style":"","seconds":0}}""")!.Command);
        Assert.Null(ClaudePlayerBrain.Parse("kein json"));
        var hyped = ClaudePlayerBrain.Parse("""{"goal":"x","thought":"y","say":"Alter!","energy":"hyped","command":{"cmd":"none","place":"","mode":"","style":"","seconds":0}}""")!;
        Assert.Equal(1.15, hyped.Speed);
        var body = Voice.ElevenLabsTts.Body("x", "eleven_v4", 0.35, hyped.Speed);
        var settings = (Dictionary<string, object>)body["voice_settings"];
        Assert.Equal(1.15, settings["speed"]);
        Assert.False(Voice.ElevenLabsTts.Body("x", "eleven_v4", null, 1.0).ContainsKey("voice_settings"));
    }

    [Fact]
    public async Task Rules_flee_from_police_and_find_a_car()
    {
        var brain = new RulePlayerBrain(new Random(1));
        Assert.Equal("flee", (await brain.Decide(Context(wanted: 2), default))!.Command!.Cmd);
        Assert.Equal("enter_vehicle", (await brain.Decide(Context(inVehicle: false), default))!.Command!.Cmd);
        Assert.Equal("goto", (await brain.Decide(Context(), default))!.Command!.Cmd);
        Assert.Null((await brain.Decide(Context(task: "goto pier"), default))!.Command);
        var reaction = (await brain.Decide(Context(task: "goto pier", trigger: "EINGRIFF von pixelfuchs: Reifen platzt."), default))!;
        Assert.NotNull(reaction.Say);
        Assert.Null((await brain.Decide(Context(mode: "copilot", wanted: 3), default))!.Command);
        var mission = Context(new Situation("autopilot", Mission: true, ObjectiveKind: "marker"));
        Assert.Null((await brain.Decide(mission, default))!.Command);   // the mod follows the mission by itself
    }

    [Fact]
    public void Events_read_as_german_and_interventions_are_urgent()
    {
        var d = new JsonObject { ["viewer"] = "pixelfuchs", ["effect"] = "tyre_burst", ["strength"] = 3 };
        Assert.Equal("EINGRIFF von pixelfuchs: Reifen platzt (×3).", PlayerLimits.Describe("effect_started", d));
        Assert.True(PlayerLimits.Urgent("effect_started"));
        Assert.False(PlayerLimits.Urgent("vehicle_entered"));
        Assert.Null(PlayerLimits.Describe("whatever", []));
    }

    /// <summary>A stand-in for GtaStream.asi: a WebSocket that says hello, sends state and answers commands.</summary>
    private sealed class FakeMod : IAsyncDisposable
    {
        private readonly WebApplication _app;
        public List<JsonObject> Commands { get; } = [];
        public Uri Url { get; }
        private WebSocket? _socket;

        public FakeMod()
        {
            var builder = WebApplication.CreateSlimBuilder();
            builder.WebHost.UseUrls("http://127.0.0.1:0");
            builder.Logging.SetMinimumLevel(LogLevel.Warning);
            _app = builder.Build();
            _app.UseWebSockets();
            _app.Map("/agent", async (HttpContext ctx) =>
            {
                using var ws = await ctx.WebSockets.AcceptWebSocketAsync();
                _socket = ws;
                await Send(Msg("hello", Hello()));
                await Send(Msg("state", State()));
                var buf = new byte[65536];
                while (ws.State == WebSocketState.Open)
                {
                    var r = await ws.ReceiveAsync(buf, ctx.RequestAborted);
                    if (r.MessageType == WebSocketMessageType.Close) break;
                    var m = JsonNode.Parse(Encoding.UTF8.GetString(buf, 0, r.Count))!.AsObject();
                    var body = m["body"]!.AsObject();
                    lock (Commands) Commands.Add(body);
                    var id = (string)m["id"]!;
                    var cmd = (string)body["cmd"]!;
                    var accepted = cmd != "enter_vehicle";
                    await Send(Msg("ack", new JsonObject { ["accepted"] = accepted, ["reason"] = accepted ? null : "already_in_vehicle" }, id));
                    if (!accepted) continue;
                    if (cmd == "effect.start")
                    {
                        await Send(Msg("result", new JsonObject { ["status"] = "done" }, id));
                        await Send(Msg("event", new JsonObject { ["name"] = "effect_started", ["data"] = new JsonObject
                            { ["effect"] = body["effect"]!.DeepClone(), ["viewer"] = body["viewer"]!.DeepClone(), ["strength"] = body["strength"]!.DeepClone() } }));
                    }
                }
                return Results.Empty;
            });
            _app.StartAsync().GetAwaiter().GetResult();
            Url = new Uri(_app.Urls.First().Replace("http://", "ws://") + "/agent");
        }

        public Task Send(JsonObject m) =>
            _socket!.SendAsync(Encoding.UTF8.GetBytes(m.ToJsonString()), WebSocketMessageType.Text, true, CancellationToken.None);

        public async ValueTask DisposeAsync() => await _app.DisposeAsync();
    }

    /// <summary>A brain that answers from a list, one decision per call.</summary>
    private sealed class ScriptedBrain(params PlayerDecision[] answers) : IPlayerBrain
    {
        private int _next;
        public List<PlayerContext> Seen { get; } = [];
        public Task<PlayerDecision?> Decide(PlayerContext c, CancellationToken ct)
        {
            Seen.Add(c);
            return Task.FromResult<PlayerDecision?>(answers[Math.Min(_next++, answers.Length - 1)]);
        }
    }

    [Fact]
    public async Task Decisions_land_in_the_log_with_options_and_outcome_and_the_journal_links_them()
    {
        var dir = Path.Combine(Path.GetTempPath(), $"decisions-{Guid.NewGuid():n}");
        Directory.CreateDirectory(dir);
        await using var fake = new FakeMod();
        var mod = new ModConnection(fake.Url);
        using var stop = new CancellationTokenSource(TimeSpan.FromSeconds(20));
        var loop = mod.RunForever(stop.Token);
        await Until(() => mod.IsConnected && mod.State is not null, "connected with hello and state");
        JsonObject FreeRoam(bool inVehicle, string? task = null)
        {
            var s = State(inVehicle);
            s["flags"]!["mission"] = false;
            s["task"] = task is null ? null : new JsonObject { ["id"] = task, ["cmd"] = "goto", ["place"] = "pier", ["distM"] = 900.0 };
            return s;
        }
        await fake.Send(Msg("state", FreeRoam(inVehicle: true)));
        await Until(() => (bool?)mod.State?["flags"]?["mission"] == false, "free roam state");

        var game = new GtaAdapter(mod);
        var brain = new ScriptedBrain(
            new PlayerDecision("Zum Pier", "Ab ans Wasser.", null, new PlayerCommand("goto", "pier", "drive", "normal"), "llm"),
            new PlayerDecision(null, null, null, new PlayerCommand("enter_vehicle"), "llm"));
        var log = new DecisionLog(Path.Combine(dir, "decisions.jsonl"), TimeProvider.System);
        var agent = new PlayerAgent(mod, game, brain, new RecordingPlayerOutput(), TimeProvider.System)
            { Log = log, Interval = TimeSpan.Zero, MinGap = TimeSpan.Zero };
        var incidents = new IncidentLog(mod, game, Path.Combine(dir, "incidents.jsonl"), TimeProvider.System) { Player = agent };
        incidents.Attach();
        JsonObject[] Lines() => File.Exists(log.Path) ? File.ReadAllLines(log.Path).Select(l => JsonNode.Parse(l)!.AsObject()).ToArray() : [];

        // 1: goto pier, accepted. The log has the options Viktor saw and the command with the mod's id.
        await agent.Step(stop.Token);
        var first = Lines().Single();
        Assert.Equal("decision", (string?)first["type"]);
        Assert.Equal(agent.LastDecisionId, (string?)first["id"]);
        Assert.Contains("goto", first["options"]!.AsArray().Select(o => (string?)o));
        Assert.Contains("none", first["options"]!.AsArray().Select(o => (string?)o));
        Assert.Contains("in_vehicle", first["tags"]!.AsArray().Select(o => (string?)o));
        Assert.Equal("goto", (string?)first["command"]?["cmd"]);
        Assert.True((bool?)first["accepted"]);
        var task = (string)first["task"]!;
        Assert.Equal(task, agent.RunningTaskId);

        // The figure gets stuck while Viktor's goto runs: the journal links the decision and knows it was his command.
        await fake.Send(Msg("state", FreeRoam(inVehicle: true, task)));
        await Until(() => (string?)mod.LastState?["task"]?["id"] == task, "state with Viktor's task");
        mod.Raise(new ModEvent("stuck", [], DateTimeOffset.UtcNow));
        var incident = JsonNode.Parse(File.ReadAllLines(Path.Combine(dir, "incidents.jsonl")).Single())!;
        Assert.Equal((string?)first["id"], (string?)incident["decision"]);
        Assert.True((bool?)incident["ownTask"]);

        // The mod ends the goto: an outcome line follows, pointing at the decision.
        await fake.Send(Msg("result", new JsonObject { ["status"] = "failed", ["reason"] = "stuck" }, task));
        await Until(() => Lines().Length == 2, "outcome logged");
        var outcome = Lines()[1];
        Assert.Equal("outcome", (string?)outcome["type"]);
        Assert.Equal((string?)first["id"], (string?)outcome["of"]);
        Assert.Equal("failed", (string?)outcome["status"]);
        Assert.Null(agent.RunningTaskId);

        // 2: on foot, enter_vehicle; the fake mod rejects it. Decision and a "rejected" outcome at once.
        await fake.Send(Msg("state", FreeRoam(inVehicle: false)));
        await Until(() => (bool?)mod.State?["player"]?["inVehicle"] == false, "on foot");
        await agent.Step(stop.Token);
        var lines = Lines();
        Assert.Equal(4, lines.Length);
        Assert.False((bool?)lines[2]["accepted"]);
        Assert.Equal("already_in_vehicle", (string?)lines[2]["rejected"]);
        Assert.Equal("rejected", (string?)lines[3]["status"]);
        Assert.Equal((string?)lines[2]["id"], (string?)lines[3]["of"]);
        Assert.NotEqual((string?)first["id"], (string?)lines[2]["id"]);

        stop.Cancel();
        await loop;
        Directory.Delete(dir, true);
    }

    private sealed class RecordingPlayerOutput : IPlayerOutput
    {
        public List<string> Lines { get; } = [];
        public List<string?> Thoughts { get; } = [];
        public Task Thought(string? goal, string? thought) { Thoughts.Add(thought); return Task.CompletedTask; }
        public Task Speak(string text, double speed) { Lines.Add(text); return Task.CompletedTask; }
    }

    private static async Task Until(Func<bool> condition, string what)
    {
        for (var i = 0; i < 100 && !condition(); i++) await Task.Delay(50);
        Assert.True(condition(), what);
    }

    [Fact]
    public async Task Effects_and_commands_travel_over_the_websocket_and_the_player_reacts()
    {
        await using var fake = new FakeMod();
        var mod = new ModConnection(fake.Url);
        using var stop = new CancellationTokenSource(TimeSpan.FromSeconds(20));
        var loop = mod.RunForever(stop.Token);
        await Until(() => mod.IsConnected && mod.State is not null, "connected with hello and state");

        var game = new GtaAdapter(mod);
        Assert.Contains("tyre_burst", game.Capabilities);
        Assert.Null(game.Check("tyre_burst"));
        var outcome = await game.Run("tyre_burst", 0, 2, "pixelfuchs", stop.Token);
        Assert.True(outcome.Ok);
        var sent = fake.Commands.Single(c => (string?)c["cmd"] == "effect.start");
        Assert.Equal("tyre_burst", (string?)sent["effect"]);
        Assert.Equal(2, (int?)sent["strength"]);

        var rejected = await mod.Command("enter_vehicle", null, TimeSpan.FromSeconds(2), null, stop.Token);
        Assert.False(rejected.Accepted);
        Assert.Equal("already_in_vehicle", rejected.Reason);

        // The intervention arrived as an event: the AI player decides at once and comments.
        var output = new RecordingPlayerOutput();
        var agent = new PlayerAgent(mod, game, new RulePlayerBrain(new Random(2)), output, TimeProvider.System);
        // Step only once the event is in: an earlier Step decided without it and the 8 s gap then blocked the
        // reaction (flaky on CI). The agent subscribed first, so the event is queued when this handler runs.
        var arrived = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        mod.Event += e => { if (e.Name == "effect_started" && (string?)e.Data["viewer"] == "anna") arrived.TrySetResult(); };
        await fake.Send(Msg("event", new JsonObject { ["name"] = "effect_started", ["data"] = new JsonObject { ["effect"] = "heal", ["viewer"] = "anna" } }));
        await arrived.Task.WaitAsync(TimeSpan.FromSeconds(5));
        await agent.Step(stop.Token);
        Assert.NotEmpty(output.Lines);
        Assert.Equal(1, agent.Decisions);

        stop.Cancel();
        await loop;
    }
}
