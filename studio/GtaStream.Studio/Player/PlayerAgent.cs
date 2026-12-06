using System.Collections.Concurrent;
using GtaStream.Studio.Game;

namespace GtaStream.Studio.Player;

/// <summary>
/// The AI player's decision loop (concept, section 4a). Decides every 30 s (quiet: 90 s) or right away on an urgent
/// event such as a viewer intervention, at most one decision at a time and at least 8 s apart. The mod keeps the
/// figure moving between decisions; this loop only picks goals, comments and speaks.
/// </summary>
public sealed class PlayerAgent
{
    public string Name { get; init; } = "Viktor";
    public TimeSpan Interval { get; init; } = TimeSpan.FromSeconds(30);
    public TimeSpan QuietInterval { get; init; } = TimeSpan.FromSeconds(90);
    public TimeSpan MinGap { get; init; } = TimeSpan.FromSeconds(8);
    public TimeSpan SpeechGap { get; init; } = TimeSpan.FromSeconds(20);
    public TimeSpan QuietSpeechGap { get; init; } = TimeSpan.FromSeconds(60);
    /// <summary>Optional: what is on screen, one sentence from a screenshot. Refreshed before urgent decisions.</summary>
    public Vision.SceneWatcher? Scene { get; init; }
    /// <summary>The skills and their preconditions: only what fits the situation reaches the brain.</summary>
    public SkillRegistry Skills { get; init; } = SkillRegistry.Default;
    /// <summary>Optional: cheat sheets for story missions, chosen by the title read from the screen.</summary>
    public MissionNotes? Notes { get; init; }
    /// <summary>Optional: where the current mission's title is kept, so a studio restart mid-mission keeps the notes.</summary>
    public string? NotesFile { get; init; }
    private string? _missionNotes;
    private bool _notesRestored;
    private DateTimeOffset _missionEndedAt = DateTimeOffset.MinValue;
    /// <summary>The cheat sheet of the running mission, if any.</summary>
    public string? CurrentNotes => _missionNotes;
    /// <summary>Optional: every decision with situation, options and outcome (decisions.jsonl).</summary>
    public DecisionLog? Log { get; init; }
    /// <summary>The commands sent and still running, by the mod's id: which decision each one came from.</summary>
    private readonly Dictionary<string, string> _decisionOfTask = [];

    private readonly ModConnection _mod;
    private readonly IGameAdapter _game;
    private readonly IPlayerBrain _brain;
    private readonly IPlayerOutput _output;
    private readonly TimeProvider _time;
    private readonly ConcurrentQueue<ModEvent> _events = new();
    private readonly List<string> _recent = [];
    private readonly List<string> _highlights = [];
    private DateTimeOffset _lastDecision = DateTimeOffset.MinValue;
    private DateTimeOffset _lastSpeech = DateTimeOffset.MinValue;
    private string? _goal;
    private (string Id, string Label)? _task;
    private string? _urgent;
    private int _newSinceSpeech;
    // The mode from the last mode_changed event: the state with the new mode arrives up to 0.5 s later, but the
    // event triggers a decision at once (5.12.: Viktor got only "none" right after F9 handed him the wheel).
    private (string Mode, DateTimeOffset At)? _eventMode;

    public int Decisions { get; private set; }
    /// <summary>For the learning journal: the last events Viktor knew and his last decision.</summary>
    public IReadOnlyList<string> RecentEvents { get { lock (_recent) return _recent.ToList(); } }
    public string? LastDecision { get; private set; }
    /// <summary>The id of the last decision in decisions.jsonl (the learning journal links to it).</summary>
    public string? LastDecisionId { get; private set; }
    /// <summary>The mod's id of the command Viktor sent last and that still runs, if any.</summary>
    public string? RunningTaskId { get { lock (_recent) return _task?.Id; } }
    public string? Goal => _goal;

    public PlayerAgent(ModConnection mod, IGameAdapter game, IPlayerBrain brain, IPlayerOutput output, TimeProvider time)
    {
        _mod = mod;
        _game = game;
        _brain = brain;
        _output = output;
        _time = time;
        mod.Event += e => _events.Enqueue(e);
        mod.Result += (id, status, reason) =>
        {
            string? decision;
            lock (_recent)
            {
                if (_task is { } t && t.Id == id) _task = null;
                _decisionOfTask.Remove(id, out decision);
            }
            if (decision is not null) Log?.Outcome(decision, status, reason);
        };
    }

    /// <summary>Once: the title of the mission that ran when the studio stopped (file younger than 30 minutes).</summary>
    private void RestoreNotes(DateTimeOffset now)
    {
        if (_notesRestored) return;
        _notesRestored = true;
        if (NotesFile is null || Notes is null || !File.Exists(NotesFile)) return;
        if (now - new DateTimeOffset(File.GetLastWriteTimeUtc(NotesFile), TimeSpan.Zero) > TimeSpan.FromMinutes(30)) return;
        var title = File.ReadAllText(NotesFile).Trim();
        if (Notes.Find(title) is not { } found) return;
        _missionNotes = found;
        _missionEndedAt = now;   // a mission start right after the restart is the same mission
        Console.WriteLine($"[spieler] Spickzettel für {title} nach Neustart wieder geladen");
    }

    public async Task RunForever(CancellationToken stop)
    {
        while (!stop.IsCancellationRequested)
        {
            try { await Step(stop); }
            catch (Exception e) when (e is not OperationCanceledException) { Console.WriteLine($"[spieler] Fehler: {e.Message}"); }
            try { await Task.Delay(TimeSpan.FromMilliseconds(500), _time, stop); } catch (OperationCanceledException) { return; }
        }
    }

    /// <summary>One look: take the new events, decide if it is time. Public for tests.</summary>
    public async Task Step(CancellationToken ct)
    {
        var now = _time.GetUtcNow();
        RestoreNotes(now);
        while (_events.TryDequeue(out var e))
        {
            if (e.Name == "mission_title" && Notes?.Find((string?)e.Data["name"] ?? "") is { } found)
            {
                _missionNotes = found;
                Console.WriteLine($"[spieler] Spickzettel für {(string?)e.Data["name"]} geladen");
                if (NotesFile is not null)
                    try { File.WriteAllText(NotesFile, (string?)e.Data["name"] ?? ""); } catch (IOException) { }
            }
            // 3.12.: the notes were dropped at the first failure; the retry from the checkpoint shows no title, so
            // Viktor played every retry of "Komplikationen" without them. A mission starting within 3 minutes of
            // the last one ending is a retry and keeps them; a later one is new and waits for its title.
            if (e.Name == "mission_ended") _missionEndedAt = e.At;
            if (e.Name == "mode_changed" && (string?)e.Data["mode"] is { } m) _eventMode = (m, e.At);
            if (e.Name == "mission_started" && _missionNotes is not null && e.At - _missionEndedAt > TimeSpan.FromMinutes(3))
            {
                _missionNotes = null;
                if (NotesFile is not null)
                    try { File.Delete(NotesFile); } catch (IOException) { }
            }
            var line = PlayerLimits.Describe(e.Name, e.Data);
            if (line is null) continue;
            Remember(line, e.Name);
            if (e.Name is not ("vehicle_entered" or "vehicle_exited" or "effect_ended" or "cutscene_started" or "cutscene_ended")) _newSinceSpeech++;
            if (PlayerLimits.Urgent(e.Name) && (_urgent is null || e.Name == "effect_started")) _urgent = line;
        }

        var state = _game.State;
        if (!_mod.IsConnected || !state.Connected || state.Mode == "pause" || state.Cutscene || state.Loading) return;
        if (now - _lastDecision < MinGap) return;
        var quiet = state.Mode == "quiet";
        var due = now - _lastDecision >= (quiet ? QuietInterval : Interval);
        if (_urgent is null && !due) return;

        var urgent = _urgent is not null;
        var trigger = _urgent ?? "Zeit für eine neue Entscheidung.";
        _urgent = null;
        _lastDecision = now;
        // A big moment: look at the screen first (at most a few seconds), so the comment fits the picture.
        if (urgent && Scene is not null) await Scene.Refresh(ct, TimeSpan.FromSeconds(6));
        await Decide(trigger, state, quiet, ct);
    }

    /// <summary>The mod's places, plus the mission objective while the map shows one.</summary>
    private IReadOnlyList<(string Id, string Name)> Places(ModHello hello)
    {
        var places = new List<(string Id, string Name)>();
        if (_mod.State?["objective"] is System.Text.Json.Nodes.JsonObject) places.Add(("objective", "aktuelles Missionsziel auf der Karte"));
        if (_mod.State?["nextMission"] is System.Text.Json.Nodes.JsonObject) places.Add(("next_mission", "Start der nächsten Story-Mission"));
        if (places.Count == 0) return hello.Places;
        places.AddRange(hello.Places);
        return places;
    }

    private void Remember(string line, string name)
    {
        var stamp = _time.GetLocalNow().ToString("HH:mm");
        _recent.Add(line);
        if (_recent.Count > 6) _recent.RemoveAt(0);
        if (name is "died" or "busted" or "effect_started" or "arrived" or "big_air" or "mode_changed")
        {
            _highlights.Add($"{stamp} {line}");
            if (_highlights.Count > 12) _highlights.RemoveAt(0);
        }
    }

    /// <summary>The mode for a decision: a mode_changed event of the last 3 s beats the (older) state.</summary>
    public static string PickMode(string stateMode, (string Mode, DateTimeOffset At)? eventMode, DateTimeOffset now)
    {
        if (eventMode is not { } em || now - em.At > TimeSpan.FromSeconds(3)) return stateMode;
        // quiet is autopilot at night (GtaAdapter): keep it when the event says autopilot.
        return em.Mode == "autopilot" && stateMode == "quiet" ? "quiet" : em.Mode;
    }

    private async Task Decide(string trigger, GameState state, bool quiet, CancellationToken ct)
    {
        var hello = _mod.Hello!;
        var now = _time.GetUtcNow();
        // Talk when something happened since the last line (or after 3 quiet minutes), never just to fill the time.
        var wantSpeech = now - _lastSpeech >= (quiet ? QuietSpeechGap : SpeechGap) &&
                         (_newSinceSpeech > 0 || now - _lastSpeech >= TimeSpan.FromMinutes(3));
        string? running;
        lock (_recent) running = _task?.Label;
        var recent = _recent.ToList();
        var mode = PickMode(state.Mode, _eventMode, now);
        var situation = Situation.From(_mod.State, mode, recent, running);
        var options = Skills.Available(situation, hello.Commands.ToHashSet(), Places(hello));
        var context = new PlayerContext(Name, mode, PlayerLimits.StateLine(_mod.State), recent, trigger, _goal,
            running, _highlights.ToList(), options.Names, options.Places, wantSpeech, situation.InVehicle, situation.Wanted, Scene?.Line(),
            _missionNotes, situation);

        var raw = await _brain.Decide(context, ct);
        Decisions++;
        if (raw is null) return;
        var d = PlayerLimits.Sanitize(raw, context);
        var decisionId = Log?.NextId();
        LastDecisionId = decisionId;
        var entry = Log is null ? null : new System.Text.Json.Nodes.JsonObject
        {
            ["trigger"] = trigger,
            ["urgent"] = trigger != "Zeit für eine neue Entscheidung.",
            ["mode"] = mode,
            ["tags"] = new System.Text.Json.Nodes.JsonArray(situation.Tags().Select(t => (System.Text.Json.Nodes.JsonNode)t).ToArray()),
            ["situation"] = DecisionLog.Describe(situation),
            ["options"] = new System.Text.Json.Nodes.JsonArray(options.Names.Append(SkillRegistry.Fallback).Select(n => (System.Text.Json.Nodes.JsonNode)n).ToArray()),
            ["places"] = new System.Text.Json.Nodes.JsonArray(options.Places.Select(p => (System.Text.Json.Nodes.JsonNode)p.Id).ToArray()),
            ["notes"] = _missionNotes is not null,
            ["source"] = d.Source,
            ["command"] = DecisionLog.Describe(d.Command),
            ["thought"] = d.Thought,
            ["goal"] = d.Goal,
        };
        // The brain chose a command that the safety net dropped: worth seeing, the precondition let it through.
        if (entry is not null && raw.Command is not null && d.Command is null) entry["dropped"] = raw.Command.ToString();
        if (d.Goal is not null) _goal = d.Goal;
        LastDecision = $"{trigger} → {d.Command?.ToString() ?? "weiter"}{(d.Say is null ? "" : $" | sagt: {d.Say}")}";
        Console.WriteLine($"[spieler/{d.Source}] {trigger} [{string.Join(",", situation.Tags())}] Optionen: " +
                          $"{string.Join(",", options.Names.Append(SkillRegistry.Fallback))} → {d.Command?.ToString() ?? "weiter"}{(d.Thought is null ? "" : $" | {d.Thought}")}");

        // Journal: after every "stuck" Viktor sent the same goto again, which reset the mod's recovery each time.
        // But if the mod no longer runs any task (it ended without us noticing), the same command is a real restart.
        var modHasTask = _mod.State?["task"] is System.Text.Json.Nodes.JsonObject;
        if (d.Command is { } same && running == same.ToString() && modHasTask)
        {
            d = d with { Command = null };
            if (entry is not null) entry["sent"] = "same_as_running";
        }
        if (d.Command is { } cmd)
        {
            var (id, outcome) = await _mod.Start(cmd.Cmd, cmd.ToArgs(), ct);
            if (entry is not null)
            {
                entry["task"] = id;
                entry["accepted"] = outcome.Accepted;
                if (!outcome.Accepted) entry["rejected"] = outcome.Reason;
            }
            if (outcome.Accepted)
            {
                lock (_recent)
                {
                    _task = (id, cmd.ToString());
                    if (decisionId is not null)
                    {
                        // A mod that never answers must not let this grow without end.
                        if (_decisionOfTask.Count > 50) _decisionOfTask.Clear();
                        _decisionOfTask[id] = decisionId;
                    }
                }
            }
            else
            {
                Console.WriteLine($"[spieler] Befehl {cmd} abgelehnt: {outcome.Reason}");
                Remember($"Befehl {cmd.Cmd} ging nicht ({outcome.Reason}).", "rejected");
            }
        }
        if (decisionId is not null && entry is not null)
        {
            Log!.Decision(decisionId, entry);
            if (entry["accepted"] is { } acc && !(bool)acc) Log.Outcome(decisionId, "rejected", (string?)entry["rejected"]);
        }
        await _output.Thought(_goal, d.Thought);
        if (d.Say is { } say)
        {
            _lastSpeech = _time.GetUtcNow();
            _newSinceSpeech = 0;
            await _output.Speak(say, d.Speed);
        }
    }
}
