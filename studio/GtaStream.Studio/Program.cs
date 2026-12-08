using Anthropic;
using GtaStream.Studio;
using GtaStream.Studio.Director;
using GtaStream.Studio.Game;
using GtaStream.Studio.Overlay;
using GtaStream.Studio.Player;
using GtaStream.Studio.Vision;
using GtaStream.Studio.Voice;

// Studio host on the streaming PC: connects to the EBS, the showrunner decides when interventions run, the overlay
// for OBS shows banners and plays the voices. The game is GTA V with GtaStream.asi (GTASTREAM_GAME=gtav, the default)
// or a stand-in (fake), the AI player decides with Claude. Settings: .env (see .env_example).
//   dotnet run --project studio/GtaStream.Studio
var envFile = EnvFile.Load();
Console.WriteLine(envFile is null ? "[start] keine .env gefunden, nur Umgebungsvariablen" : $"[start] Einstellungen aus {envFile}");
string? Env(string key) => Environment.GetEnvironmentVariable(key) is { Length: > 0 } v ? v : null;
TeeLog.Install(Env("GTASTREAM_LOG") ?? "studio.log");
CostMeter.Init(Env("GTASTREAM_COSTS") ?? "costs");

// Recording profile (Matthias plays the story himself, 8.12.): only the mod connection and the subtitle reader, no
// EBS, no Viktor, no voices. studio/host.sh start aufnahme (or autostart on) runs it.
if (args.Contains("--aufnahme") || Env("GTASTREAM_PROFILE") == "aufnahme")
    return await RecordingProfile.Run(Env);

var url = new Uri(Env("GTASTREAM_EBS") ?? "ws://127.0.0.1:5090/api/v1/studio");
var token = Env("GTASTREAM_STUDIO_TOKEN");
if (token is null)
{
    Console.Error.WriteLine("GTASTREAM_STUDIO_TOKEN fehlt (in .env eintragen, auf dem Testserver: das Admin-Token).");
    return 1;
}

// Texts: Claude with checks, templates as fallback.
INarrator narrator = new TemplateNarrator();
if (Env("ANTHROPIC_API_KEY") is not null)
{
    var model = Env("GTASTREAM_LLM_MODEL") ?? "claude-haiku-5-5";
    narrator = new CheckedNarrator(new ClaudeNarrator(new AnthropicClient(), model), narrator, TimeSpan.FromSeconds(4));
    Console.WriteLine($"[regie] Texte mit {model}, Vorlagen als Ersatz");
}
else Console.WriteLine("[regie] Kein ANTHROPIC_API_KEY: Texte aus Vorlagen");

// Voice: ElevenLabs in the premium hours, Piper otherwise, silent if neither is set up.
var http = new HttpClient { Timeout = TimeSpan.FromSeconds(15) };
var voices = ElevenLabsTts.VoicesFrom(Env);
ElevenLabsTts? premium = Env("ELEVENLABS_API_KEY") is { } elKey && voices.Count > 0
    ? new ElevenLabsTts(http, elKey, voices, Env("ELEVENLABS_MODEL") ?? "eleven_flash_v2_5",
        ElevenLabsTts.ParseStability(Env("ELEVENLABS_STABILITY")))
    : null;
if (premium is not null)
    Console.WriteLine($"[stimme] ElevenLabs Showrunnerin {(voices.ContainsKey(Speaker.Showrunner) ? "an" : "fehlt")}, KI-Spieler {(voices.ContainsKey(Speaker.Player) ? "an" : "fehlt")}");
ITts? local = Env("PIPER_PATH") is { } piper && Env("PIPER_VOICE") is { } piperVoice
    ? new PiperTts(piper, piperVoice, Env("PIPER_VOICE_PLAYER")) : null;
var (from, to) = HybridTts.ParseHours(Env("GTASTREAM_TTS_PREMIUM_HOURS"));
ITts tts = premium is null && local is null ? new NoTts() : new HybridTts(premium, local, from, to, TimeProvider.System);
if (Env("GTASTREAM_VOICE") == "off")
{
    tts = new NoTts();   // e.g. test nights: subtitles only, no ElevenLabs costs
    Console.WriteLine("[stimme] GTASTREAM_VOICE=off: stumm, nur Untertitel");
}
Console.WriteLine($"[stimme] ElevenLabs {(premium is null ? "aus" : $"{from}–{to} Uhr")}, Piper {(local is null ? "aus" : "an")}");

var overlay = new OverlayHub(tts);
IGameAdapter game;
ModConnection? mod = null;
PlayerAgent? player = null;
SceneWatcher? scene = null;
MissionRetry? retry = null;
IncidentLog? incidents = null;
SubtitleLog? dialogues = null;
ScreenReader? screenText = null;
if ((Env("GTASTREAM_GAME") ?? "gtav") == "fake")
{
    game = new FakeAdapter();
    Console.WriteLine("[spiel] GTASTREAM_GAME=fake: kein echtes Spiel, kein KI-Spieler");
}
else
{
    mod = new ModConnection(new Uri(Env("GTASTREAM_MOD_URL") ?? "ws://127.0.0.1:7777/agent"));
    game = new GtaAdapter(mod, GtaAdapter.QuietHours(Env("GTASTREAM_QUIET_HOURS"), TimeProvider.System));
    var playerName = Env("GTASTREAM_PLAYER_NAME") ?? "Viktor";
    IPlayerBrain brain = new Decider(null, new RulePlayerBrain(), TimeSpan.FromSeconds(8));
    if (Env("ANTHROPIC_API_KEY") is not null)
    {
        var playerModel = Env("GTASTREAM_PLAYER_MODEL") ?? "claude-haiku-5-5";
        brain = new Decider(new ClaudePlayerBrain(new AnthropicClient(), playerModel), brain, TimeSpan.FromSeconds(8));
        Console.WriteLine($"[spieler] {playerName} entscheidet mit {playerModel}, Regeln als Ersatz");
    }
    else Console.WriteLine($"[spieler] Kein ANTHROPIC_API_KEY: {playerName} folgt einfachen Regeln");
    // Viktor sees the screen: OBS screenshots, described by Claude. Needs ANTHROPIC_API_KEY and obs-websocket.
    if (Env("ANTHROPIC_API_KEY") is not null && Env("GTASTREAM_VISION") != "off")
    {
        var shots = new ObsScreenshots(new Uri(Env("GTASTREAM_OBS_URL") ?? "ws://127.0.0.1:4455"), Env("GTASTREAM_OBS_PASSWORD"), Env("GTASTREAM_OBS_SOURCE"));
        var visionModel = Env("GTASTREAM_VISION_MODEL") ?? "claude-haiku-5-5";
        scene = new SceneWatcher(shots, new ClaudeSceneDescriber(new AnthropicClient(), visionModel), game, TimeProvider.System)
        {
            Every = TimeSpan.FromSeconds(int.TryParse(Env("GTASTREAM_VISION_EVERY"), out var ve) ? Math.Clamp(ve, 30, 600) : 75),
        };
        Console.WriteLine($"[bild] {playerName} sieht den Bildschirm über OBS ({Env("GTASTREAM_OBS_SOURCE") ?? "aktuelle Szene"}), {visionModel}");
    }
    // "Mission failed": seen on screen by tools/gtactl.py, Viktor reacts, then restart (see Game/MissionRetry.cs).
    if (Env("GTASTREAM_RETRY_CMD") != "off" && File.Exists("tools/gtactl.py"))
    {
        retry = new MissionRetry(mod, game, Path.GetFullPath("tools/gtactl.py"));
        Console.WriteLine("[spiel] Nach „Mission fehlgeschlagen“ startet die KI die Mission selbst neu");
    }
    player = new PlayerAgent(mod, game, brain, new OverlayPlayerOutput(overlay, playerName), TimeProvider.System)
    {
        Scene = scene,
        Notes = MissionNotes.Load(Env("GTASTREAM_MISSIONS") ?? "studio/GtaStream.Studio/Player/missions.json"),
        NotesFile = "studio/current-mission.txt",
        Name = playerName,
        // Every decision with situation, options and outcome; GTASTREAM_DECISIONS=off turns it off.
        Log = Env("GTASTREAM_DECISIONS") is "off" ? null : new DecisionLog(Env("GTASTREAM_DECISIONS") ?? "decisions.jsonl", TimeProvider.System),
        Interval = TimeSpan.FromSeconds(int.TryParse(Env("GTASTREAM_PLAYER_EVERY"), out var every) ? Math.Clamp(every, 10, 300) : 30),
    };
    // The characters' subtitles as a model for Viktor's way of talking (dialogues.jsonl). GTASTREAM_DIALOGUES=off disables it.
    if (Env("ANTHROPIC_API_KEY") is not null && Env("GTASTREAM_DIALOGUES") != "off" && File.Exists("tools/gtactl.py"))
    {
        dialogues = new SubtitleLog(new AnthropicClient(), Env("GTASTREAM_VISION_MODEL") ?? "claude-haiku-5-5", mod,
            Path.GetFullPath("tools/gtactl.py"), Env("GTASTREAM_DIALOGUE_FILE") ?? "dialogues.jsonl");
        Console.WriteLine("[dialog] Untertitel der Figuren werden nach dialogues.jsonl mitgeschrieben");
    }
    // Tutorial hints and mission titles from the screen (Vision/ScreenReader.cs).
    if (Env("ANTHROPIC_API_KEY") is not null && File.Exists("tools/gtactl.py"))
    {
        screenText = new ScreenReader(new AnthropicClient(), Env("GTASTREAM_VISION_MODEL") ?? "claude-haiku-5-5", mod, Path.GetFullPath("tools/gtactl.py"));
        screenText.Attach();
        Console.WriteLine($"[bildtext] Hinweise und Missionstitel werden vom Bild gelesen, Spickzettel: {player.Notes?.Count ?? 0} Missionen");
    }
    incidents = new IncidentLog(mod, game, Env("GTASTREAM_INCIDENTS") ?? "incidents.jsonl", TimeProvider.System) { Player = player };
    incidents.Attach();
}
var director = new Showrunner(game, narrator, overlay, TimeProvider.System);
var ebs = new EbsConnection(url, token, game, director);

// Overlay server, only on this machine.
var overlayUrl = Env("GTASTREAM_OVERLAY_URL") ?? "http://127.0.0.1:7780";
var builder = WebApplication.CreateSlimBuilder();
builder.WebHost.UseUrls(overlayUrl);
builder.Logging.SetMinimumLevel(LogLevel.Warning);
var app = builder.Build();
app.UseWebSockets();
var page = OverlayHub.Page();
app.MapGet("/", () => Results.Content(page, "text/html; charset=utf-8"));
app.MapGet("/audio/{id}", (string id) => overlay.Audio(id) is { } a ? Results.File(a.Audio, a.ContentType) : Results.NotFound());
app.Map("/ws", async (HttpContext ctx) =>
{
    if (!ctx.WebSockets.IsWebSocketRequest) return Results.BadRequest();
    using var ws = await ctx.WebSockets.AcceptWebSocketAsync();
    await overlay.Run(ws, ctx.RequestAborted);
    return Results.Empty;
});

using var stop = new CancellationTokenSource();
Console.CancelKeyPress += (_, e) => { e.Cancel = true; stop.Cancel(); };
await app.StartAsync(stop.Token);
Console.WriteLine($"[overlay] OBS-Browser-Quelle: {overlayUrl}/  (Test im Browser: {overlayUrl}/?debug)");

var statusLoop = Task.Run(async () =>
{
    while (!stop.IsCancellationRequested)
    {
        var (tension, target, phase) = director.Pulse();
        await overlay.Status(new { mode = game.State.Mode, ebsConnected = ebs.IsConnected, tension, target, phase, queue = director.QueueLength });
        try { await Task.Delay(1000, stop.Token); } catch (OperationCanceledException) { }
    }
});

var modLoop = mod?.RunForever(stop.Token) ?? Task.CompletedTask;
var sceneLoop = scene?.RunForever(stop.Token) ?? Task.CompletedTask;
var retryLoop = retry?.RunForever(stop.Token) ?? Task.CompletedTask;
var incidentLoop = incidents?.RunForever(stop.Token) ?? Task.CompletedTask;
var dialogueLoop = dialogues?.RunForever(stop.Token) ?? Task.CompletedTask;
var screenLoop = screenText?.RunForever(stop.Token) ?? Task.CompletedTask;
var playerLoop = player?.RunForever(stop.Token) ?? Task.CompletedTask;
await ebs.RunForever(stop.Token);
await statusLoop;
await modLoop;
await playerLoop;
await sceneLoop;
await retryLoop;
await incidentLoop;
await dialogueLoop;
await screenLoop;
await app.StopAsync();
return 0;
