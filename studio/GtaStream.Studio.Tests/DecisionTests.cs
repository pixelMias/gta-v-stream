using System.Diagnostics;
using System.Text.Json.Nodes;
using GtaStream.Studio.Player;
using Xunit;

namespace GtaStream.Studio.Tests;

/// <summary>Entscheidungskern phase 1: situation tags, skill preconditions, decider with retry and fallback.</summary>
public class DecisionTests
{
    /// <summary>A scripted stand-in for Claude: answers in order, counts calls, optionally hangs.</summary>
    private sealed class FakeLlm(params PlayerDecision?[] answers) : IPlayerBrain
    {
        public List<PlayerContext> Calls { get; } = [];
        public bool Hang { get; init; }
        public bool Throw { get; init; }

        public async Task<PlayerDecision?> Decide(PlayerContext c, CancellationToken ct)
        {
            Calls.Add(c);
            if (Throw) throw new HttpRequestException("kaputt");
            if (Hang) await Task.Delay(Timeout.Infinite, CancellationToken.None);   // ignores the token on purpose
            return Calls.Count <= answers.Length ? answers[Calls.Count - 1] : null;
        }
    }

    private static PlayerDecision Pick(string cmd, string? place = null) =>
        new("Ziel", "Gedanke", "Spruch", new PlayerCommand(cmd, place), "llm");

    private static PlayerContext Free(int wanted = 0, bool inVehicle = true) =>
        GameAdapterTests.Context(new Situation("autopilot", InVehicle: inVehicle, Wanted: wanted));

    private static Decider NewDecider(IPlayerBrain? llm, TimeSpan? timeout = null) =>
        new(llm, new RulePlayerBrain(new Random(3)), timeout ?? TimeSpan.FromSeconds(5));

    [Fact]
    public async Task Valid_choice_is_taken_with_source_llm()
    {
        var llm = new FakeLlm(Pick("goto", "pier"));
        var d = (await NewDecider(llm).Decide(Free(), default))!;
        Assert.Equal("llm", d.Source);
        Assert.Equal(new PlayerCommand("goto", "pier"), d.Command);
        Assert.Single(llm.Calls);
    }

    [Fact]
    public async Task Unavailable_skill_gets_one_retry_with_the_error_then_the_fallback()
    {
        // fight with nobody around: not choosable, twice in a row
        var llm = new FakeLlm(Pick("fight"), Pick("exit_vehicle"));
        var c = Free();
        Assert.DoesNotContain("fight", c.Commands);
        var d = (await new Decider(llm, new FakeLlm(Pick("teleport")), TimeSpan.FromSeconds(5)).Decide(c, default))!;
        Assert.Equal(2, llm.Calls.Count);
        Assert.Null(llm.Calls[0].Correction);
        Assert.Contains("fight", llm.Calls[1].Correction);
        Assert.Equal("fallback", d.Source);
        Assert.Null(d.Command);
    }

    [Fact]
    public async Task Retry_that_fixes_the_answer_counts_as_llm_retry()
    {
        var llm = new FakeLlm(Pick("goto", "mond"), Pick("goto", "flughafen"));
        var d = (await NewDecider(llm).Decide(Free(), default))!;
        Assert.Equal("llm_retry", d.Source);
        Assert.Equal("flughafen", d.Command!.Place);
        Assert.Contains("pier", llm.Calls[1].Correction);
    }

    [Fact]
    public async Task Garbage_twice_falls_back_to_the_rules()
    {
        var llm = new FakeLlm(null, null);
        var d = (await NewDecider(llm).Decide(Free(wanted: 2), default))!;
        Assert.Equal(2, llm.Calls.Count);
        Assert.Equal("rules", d.Source);
        Assert.Equal("flee", d.Command!.Cmd);
    }

    [Fact]
    public async Task Hanging_llm_falls_back_after_the_timeout_without_retry()
    {
        var llm = new FakeLlm { Hang = true };
        var watch = Stopwatch.StartNew();
        var d = (await NewDecider(llm, TimeSpan.FromMilliseconds(200)).Decide(Free(), default))!;
        Assert.True(watch.Elapsed < TimeSpan.FromSeconds(3), $"took {watch.Elapsed}");
        Assert.Single(llm.Calls);
        Assert.Equal("rules", d.Source);
        var broken = new FakeLlm { Throw = true };
        Assert.Equal("rules", (await NewDecider(broken).Decide(Free(), default))!.Source);
        Assert.Single(broken.Calls);
    }

    [Fact]
    public async Task Only_option_needs_no_llm_and_asks_for_text_only_when_a_line_is_due()
    {
        var copilot = GameAdapterTests.Context(new Situation("copilot", InVehicle: true, Wanted: 3), wantSpeech: false);
        Assert.Empty(copilot.Commands);
        var silent = new FakeLlm(Pick("flee"));
        var d = (await NewDecider(silent).Decide(copilot, default))!;
        Assert.Empty(silent.Calls);
        Assert.Equal("only_option", d.Source);
        Assert.Null(d.Command);

        var talker = new FakeLlm(Pick("flee"));
        var spoken = (await NewDecider(talker).Decide(copilot with { WantSpeech = true }, default))!;
        Assert.True(Assert.Single(talker.Calls).TextOnly);
        Assert.Equal("Spruch", spoken.Say);
        Assert.Null(spoken.Command);   // even if the model sneaks one in
        Assert.Equal("only_option", spoken.Source);
    }

    [Fact]
    public void Text_only_schema_has_no_command_and_the_enum_holds_only_the_options()
    {
        var textOnly = ClaudePlayerBrain.Schema([], [], textOnly: true);
        Assert.DoesNotContain("command", textOnly["properties"].GetRawText());
        Assert.DoesNotContain("command", textOnly["required"].GetRawText());
        var normal = ClaudePlayerBrain.Schema(["goto", "fight"], ["objective"]);
        var cmd = JsonNode.Parse(normal["properties"].GetRawText())!["command"]!["properties"]!["cmd"]!["enum"]!.AsArray();
        Assert.Equal(["goto", "fight", "none"], cmd.Select(n => (string)n!).ToArray());
    }

    [Theory]
    [InlineData("flee", "wanted", true)]
    [InlineData("flee", "calm", false)]
    [InlineData("flee", "mission_wanted", false)]
    [InlineData("fight", "attacked", true)]
    [InlineData("fight", "calm", false)]
    [InlineData("enter_vehicle", "on_foot", true)]
    [InlineData("enter_vehicle", "calm", false)]
    [InlineData("enter_vehicle", "mission_on_foot", false)]
    [InlineData("enter_vehicle", "mission_enemy_on_foot", true)]
    [InlineData("wander", "calm", true)]
    [InlineData("wander", "mission", false)]
    [InlineData("idle", "mission", false)]
    [InlineData("stop", "calm", true)]
    [InlineData("stop", "on_foot", false)]
    [InlineData("goto", "calm", true)]
    [InlineData("goto", "mission", false)]
    [InlineData("goto", "mission_own_task", true)]
    [InlineData("fight", "mission_stealth_attacked", false)]
    [InlineData("fight", "mission_unarmed_enemy", false)]
    [InlineData("fight", "mission_armed_enemy", true)]
    [InlineData("goto", "mission_far_on_foot", false)]
    [InlineData("goto", "mission_near_on_foot", true)]
    [InlineData("goto", "on_foot", false)]
    [InlineData("exit_vehicle", "calm", false)]
    [InlineData("goto", "copilot", false)]
    [InlineData("goto", "dead", false)]
    public void Preconditions_decide_what_the_model_sees(string skill, string situation, bool available)
    {
        var s = situation switch
        {
            "wanted" => new Situation("autopilot", InVehicle: true, Wanted: 2),
            "mission_wanted" => new Situation("autopilot", InVehicle: true, Wanted: 2, Mission: true, ObjectiveKind: "marker"),
            "attacked" => new Situation("autopilot", InVehicle: true, AttackedRecently: true),
            "on_foot" => new Situation("autopilot"),
            "mission_on_foot" => new Situation("autopilot", Mission: true, ObjectiveKind: "vehicle"),
            "mission_enemy_on_foot" => new Situation("autopilot", Mission: true, ObjectiveKind: "person", ObjectiveHostile: true),
            "mission" => new Situation("autopilot", InVehicle: true, Mission: true, ObjectiveKind: "marker", ObjectiveDistM: 900),
            "mission_own_task" => new Situation("autopilot", InVehicle: true, Mission: true, ObjectiveKind: "marker", ObjectiveDistM: 900, RunningTask: "fight"),
            "mission_stealth_attacked" => new Situation("autopilot", Mission: true, ObjectiveKind: "vehicle", AttackedRecently: true, Stealth: true),
            "mission_unarmed_enemy" => new Situation("autopilot", Mission: true, ObjectiveKind: "person", ObjectiveHostile: true, ObjectiveArmed: false),
            "mission_armed_enemy" => new Situation("autopilot", Mission: true, ObjectiveKind: "person", ObjectiveHostile: true),
            "mission_near_on_foot" => new Situation("autopilot", Mission: true, ObjectiveKind: "marker", ObjectiveDistM: 120, RunningTask: "fight"),
            "mission_far_on_foot" => new Situation("autopilot", Mission: true, ObjectiveKind: "marker", ObjectiveDistM: 900, RunningTask: "fight"),
            "copilot" => new Situation("copilot", InVehicle: true),
            "dead" => new Situation("autopilot", Dead: true),
            _ => new Situation("autopilot", InVehicle: true),
        };
        var c = GameAdapterTests.Context(s);
        Assert.Equal(available, c.Commands.Contains(skill));
        if (skill == "goto" && situation == "mission_own_task") Assert.Equal(["objective"], c.Places.Select(p => p.Id).ToArray());
    }

    [Fact]
    public void Throwing_precondition_means_not_available_and_mod_commands_limit_the_choice()
    {
        var registry = new SkillRegistry([new Skill("wander", "x", _ => throw new InvalidOperationException()), new Skill("stop", "y", _ => true)]);
        var s = new Situation("autopilot", InVehicle: true);
        Assert.Equal(["stop"], registry.Available(s, ["wander", "stop"], []).Names);
        Assert.Empty(registry.Available(s, ["wander"], []).Names);
    }

    [Fact]
    public void Situation_and_tags_come_from_the_mod_state()
    {
        var state = JsonNode.Parse("""
            { "player": { "speedKmh": 87, "health": 0.35, "wanted": 3, "inVehicle": true, "dead": false, "armed": true },
              "vehicle": { "model": "Buffalo", "damage": 0.7 },
              "flags": { "mission": false },
              "nextMission": { "distM": 2500 },
              "task": { "id": "c-17", "cmd": "goto", "place": "pier", "distM": 1300 } }
            """)!.AsObject();
        state["player"]!["stealth"] = true;
        var s = Situation.From(state, "autopilot", ["Jemand greift dich an."], null);
        Assert.True(s.Stealth);
        Assert.Equal(35, s.HealthPct);
        Assert.Equal("goto pier", s.RunningTask);
        Assert.True(s.Combat);
        Assert.Equal(
            ["in_vehicle", "wanted", "free_roam", "wanted_high", "low_health", "fast", "vehicle_damaged", "enemy", "stealth", "armed", "goal:next_mission"],
            s.Tags().ToArray());

        state["objective"] = new JsonObject { ["kind"] = "person", ["distM"] = 12.0, ["armed"] = false };
        state["vehicle"] = null;
        state["player"]!["inVehicle"] = false;
        state["task"] = null;
        var mission = Situation.From(state, "autopilot", [], "goto pier");
        Assert.True(mission.Mission);
        Assert.Null(mission.RunningTask);   // the mod runs nothing, whatever the agent still remembers
        Assert.Contains("objective:person", mission.Tags());
        Assert.Contains("on_foot", mission.Tags());
        Assert.False(mission.Combat);
        Assert.False(mission.ObjectiveArmed);
    }

    [Fact]
    public void Fresh_mode_event_beats_the_older_state()
    {
        var now = DateTimeOffset.UnixEpoch.AddHours(1);
        Assert.Equal("autopilot", PlayerAgent.PickMode("copilot", ("autopilot", now.AddSeconds(-0.2)), now));
        Assert.Equal("copilot", PlayerAgent.PickMode("autopilot", ("copilot", now), now));
        Assert.Equal("autopilot", PlayerAgent.PickMode("autopilot", ("copilot", now.AddSeconds(-5)), now));
        Assert.Equal("quiet", PlayerAgent.PickMode("quiet", ("autopilot", now), now));
        Assert.Equal("copilot", PlayerAgent.PickMode("copilot", null, now));
    }
}
