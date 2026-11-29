using System.Collections.Concurrent;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json.Nodes;

namespace GtaStream.Studio.Game;

/// <summary>What the mod can do, from its hello (docs/mod-protokoll.md).</summary>
public sealed record ModHello(
    string Game, string Adapter, IReadOnlyList<string> Commands, IReadOnlySet<string> Effects,
    IReadOnlyDictionary<string, IReadOnlyList<string>> Requires, IReadOnlyList<(string Id, string Name)> Places);

/// <summary>An event from the game: died, wanted_changed, effect_started, arrived …</summary>
public sealed record ModEvent(string Name, JsonObject Data, DateTimeOffset At);

/// <summary>Answer to a command: ack (accepted or rejected with reason) and, if waited for, the result status.</summary>
public sealed record CommandOutcome(bool Accepted, string? Reason, string? Status = null);

/// <summary>
/// Client for the mod's WebSocket in the game (ws://127.0.0.1:7777/agent). Reconnects on its own, so the game may start
/// after the studio host and may crash. Keeps the latest state, hands out events and matches ack/result to commands.
/// </summary>
public sealed class ModConnection(Uri url, TimeProvider? time = null)
{
    private readonly TimeProvider _time = time ?? TimeProvider.System;
    private ClientWebSocket? _socket;
    private readonly SemaphoreSlim _send = new(1, 1);
    private readonly ConcurrentDictionary<string, Pending> _pending = new();
    private int _seq;
    private volatile JsonObject? _state;
    private DateTimeOffset _stateAt = DateTimeOffset.MinValue;

    private sealed class Pending
    {
        public TaskCompletionSource<CommandOutcome> Ack { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public TaskCompletionSource<CommandOutcome> Result { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);
    }

    public ModHello? Hello { get; private set; }
    public bool IsConnected => _socket is { State: WebSocketState.Open } && Hello is not null;

    /// <summary>Latest state body, null if none or older than 3 s (game frozen, loading or gone).</summary>
    /// <summary>Latest state body however old (the game stops sending while it shows its fail screen).</summary>
    public JsonObject? LastState => _state;

    public JsonObject? State => _time.GetUtcNow() - _stateAt < TimeSpan.FromSeconds(3) ? _state : null;

    /// <summary>Raised on the receive loop: keep handlers short.</summary>
    public event Action<ModEvent>? Event;
    public event Action<ModHello>? HelloReceived;
    /// <summary>Every result: ref, status, reason. The AI player tracks its commands with it.</summary>
    public event Action<string, string, string?>? Result;

    public async Task RunForever(CancellationToken stop)
    {
        var backoff = TimeSpan.FromSeconds(1);
        var announced = false;
        while (!stop.IsCancellationRequested)
        {
            try
            {
                using var socket = new ClientWebSocket();
                socket.Options.KeepAliveInterval = TimeSpan.FromSeconds(5);
                using (var connectCts = CancellationTokenSource.CreateLinkedTokenSource(stop))
                {
                    connectCts.CancelAfter(TimeSpan.FromSeconds(3));
                    await socket.ConnectAsync(url, connectCts.Token);
                }
                _socket = socket;
                backoff = TimeSpan.FromSeconds(1);
                announced = false;
                Console.WriteLine($"[spiel] verbunden mit dem Mod ({url})");
                await ReceiveLoop(socket, stop);
            }
            catch (OperationCanceledException) when (stop.IsCancellationRequested) { return; }
            catch (Exception e) when (e is WebSocketException or IOException or OperationCanceledException or HttpRequestException)
            {
                if (!announced) Console.WriteLine($"[spiel] Mod nicht erreichbar ({url}), versuche es weiter. Läuft GTA mit GtaStream.asi?");
                announced = true;
            }
            if (_socket is not null) Console.WriteLine("[spiel] Verbindung zum Mod getrennt");
            _socket = null;
            Hello = null;
            _state = null;
            foreach (var (id, p) in _pending)
            {
                p.Ack.TrySetResult(new CommandOutcome(false, "game_offline"));
                p.Result.TrySetResult(new CommandOutcome(false, "game_offline", "failed"));
                _pending.TryRemove(id, out _);
            }
            try { await Task.Delay(backoff, stop); } catch (OperationCanceledException) { return; }
            backoff = TimeSpan.FromSeconds(Math.Min(5, backoff.TotalSeconds * 2));
        }
    }

    private async Task ReceiveLoop(ClientWebSocket socket, CancellationToken ct)
    {
        var buffer = new byte[64 * 1024];
        while (socket.State == WebSocketState.Open)
        {
            using var ms = new MemoryStream();
            WebSocketReceiveResult r;
            do
            {
                r = await socket.ReceiveAsync(buffer, ct);
                if (r.MessageType == WebSocketMessageType.Close) return;
                ms.Write(buffer, 0, r.Count);
            } while (!r.EndOfMessage);
            JsonObject? msg;
            try { msg = JsonNode.Parse(ms.ToArray()) as JsonObject; }
            catch (System.Text.Json.JsonException) { continue; }
            if (msg is not null) Handle(msg);
        }
    }

    /// <summary>Hands an event to the listeners as if the mod had sent it (fail screen seen from outside the game).</summary>
    public void Raise(ModEvent e) => Event?.Invoke(e);

    /// <summary>One message from the mod. Public for tests.</summary>
    public void Handle(JsonObject msg)
    {
        var body = msg["body"] as JsonObject ?? [];
        var reference = (string?)msg["ref"];
        switch ((string?)msg["type"])
        {
            case "hello":
                Hello = ParseHello(body);
                Console.WriteLine($"[spiel] Mod {Hello.Adapter}: {Hello.Effects.Count} Effekte, {Hello.Commands.Count} Befehle, {Hello.Places.Count} Orte");
                HelloReceived?.Invoke(Hello);
                break;
            case "state":
                _state = body;
                _stateAt = _time.GetUtcNow();
                break;
            case "event":
                Event?.Invoke(new ModEvent((string?)body["name"] ?? "?", body["data"] as JsonObject ?? [], _time.GetUtcNow()));
                break;
            case "ack" when reference is not null:
                var accepted = (bool?)body["accepted"] ?? false;
                var outcome = new CommandOutcome(accepted, (string?)body["reason"]);
                Get(reference).Ack.TrySetResult(outcome);
                if (!accepted)
                {
                    Get(reference).Result.TrySetResult(outcome with { Status = "rejected" });
                    _pending.TryRemove(reference, out _);
                }
                break;
            case "result" when reference is not null:
                var status = (string?)body["status"] ?? "done";
                var reason = (string?)body["reason"];
                var p = Get(reference);
                p.Ack.TrySetResult(new CommandOutcome(true, null));   // a result may overtake its ack
                p.Result.TrySetResult(new CommandOutcome(true, reason, status));
                _pending.TryRemove(reference, out _);
                Result?.Invoke(reference, status, reason);
                break;
        }
    }

    private Pending Get(string id) => _pending.GetOrAdd(id, _ => new Pending());

    public static ModHello ParseHello(JsonObject b)
    {
        static List<string> Strings(JsonNode? n) => (n as JsonArray)?.Select(x => (string?)x).OfType<string>().ToList() ?? [];
        var requires = new Dictionary<string, IReadOnlyList<string>>();
        if (b["requires"] is JsonObject req)
            foreach (var (k, v) in req) requires[k] = Strings(v);
        var places = (b["places"] as JsonArray)?.OfType<JsonObject>()
            .Select(p => ((string?)p["id"] ?? "", (string?)p["name"] ?? (string?)p["id"] ?? ""))
            .Where(p => p.Item1.Length > 0).ToList() ?? [];
        return new ModHello((string?)b["game"] ?? "gtav", (string?)b["adapter"] ?? "?", Strings(b["commands"]),
            Strings(b["effects"]).ToHashSet(), requires, places);
    }

    /// <summary>
    /// Sends a command. Returns after the ack, or after the result when <paramref name="resultTimeout"/> is given.
    /// A timeout counts as rejected with reason "timeout".
    /// </summary>
    public async Task<CommandOutcome> Command(string cmd, JsonObject? args, TimeSpan ackTimeout, TimeSpan? resultTimeout, CancellationToken ct) =>
        (await Send(cmd, args, ackTimeout, resultTimeout, ct)).Outcome;

    /// <summary>Starts a command and returns after its ack, with the id its result will carry.</summary>
    public Task<(string Id, CommandOutcome Outcome)> Start(string cmd, JsonObject? args, CancellationToken ct) =>
        Send(cmd, args, TimeSpan.FromSeconds(3), null, ct);

    private async Task<(string Id, CommandOutcome Outcome)> Send(string cmd, JsonObject? args, TimeSpan ackTimeout, TimeSpan? resultTimeout, CancellationToken ct)
    {
        var id = $"c-{Interlocked.Increment(ref _seq)}";
        var socket = _socket;
        if (socket is null || Hello is null) return (id, new CommandOutcome(false, "game_offline"));
        var body = args?.DeepClone().AsObject() ?? [];
        body["cmd"] = cmd;
        var p = Get(id);
        try
        {
            await SendRaw(socket, new JsonObject
            {
                ["v"] = 1, ["type"] = "command", ["id"] = id, ["ts"] = _time.GetUtcNow().ToUnixTimeMilliseconds(), ["body"] = body,
            }, ct);
        }
        catch (Exception e) when (e is WebSocketException or IOException or ObjectDisposedException)
        {
            _pending.TryRemove(id, out _);
            return (id, new CommandOutcome(false, "game_offline"));
        }
        var ack = await WaitOr(p.Ack.Task, ackTimeout, new CommandOutcome(false, "timeout"), ct);
        if (!ack.Accepted || resultTimeout is null)
        {
            if (!ack.Accepted) _pending.TryRemove(id, out _);
            return (id, ack);
        }
        var result = await WaitOr(p.Result.Task, resultTimeout.Value, new CommandOutcome(true, "timeout", "failed"), ct);
        _pending.TryRemove(id, out _);
        return (id, result);
    }

    private async Task<T> WaitOr<T>(Task<T> task, TimeSpan timeout, T fallback, CancellationToken ct)
    {
        var done = await Task.WhenAny(task, Task.Delay(timeout, _time, ct));
        return done == task ? await task : fallback;
    }

    private async Task SendRaw(ClientWebSocket socket, JsonObject msg, CancellationToken ct)
    {
        await _send.WaitAsync(ct);
        try { await socket.SendAsync(Encoding.UTF8.GetBytes(msg.ToJsonString()), WebSocketMessageType.Text, true, ct); }
        finally { _send.Release(); }
    }
}
