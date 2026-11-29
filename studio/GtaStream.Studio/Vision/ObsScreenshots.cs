using System.Net.WebSockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace GtaStream.Studio.Vision;

/// <summary>A JPEG of what the stream shows right now; null if OBS is not reachable.</summary>
public interface IScreenshots
{
    Task<byte[]?> Take(CancellationToken ct);
}

/// <summary>
/// Screenshots from OBS over obs-websocket 5 (OBS 28+, Tools → WebSocket Server Settings). Takes the game source
/// (GTASTREAM_OBS_SOURCE) or, without one, the current program scene. Connects per screenshot: one every minute or so
/// does not need a standing connection, and OBS may be restarted in between.
/// </summary>
public sealed class ObsScreenshots(Uri url, string? password, string? source, int width = 768) : IScreenshots
{
    private bool _warned;

    public async Task<byte[]?> Take(CancellationToken ct)
    {
        try
        {
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(TimeSpan.FromSeconds(6));
            using var ws = new ClientWebSocket();
            await ws.ConnectAsync(url, cts.Token);
            var hello = await Receive(ws, cts.Token);
            var identify = new JsonObject { ["rpcVersion"] = 1, ["eventSubscriptions"] = 0 };
            if (hello?["d"]?["authentication"] is JsonObject auth)
            {
                if (password is null) return Warn("OBS verlangt ein Passwort (GTASTREAM_OBS_PASSWORD)");
                identify["authentication"] = AuthString(password, (string)auth["salt"]!, (string)auth["challenge"]!);
            }
            await Send(ws, 1, identify, cts.Token);
            var identified = await Receive(ws, cts.Token);
            if ((int?)identified?["op"] != 2) return Warn("OBS hat die Anmeldung abgelehnt (Passwort?)");

            var name = source;
            if (name is null)
            {
                var scene = await Request(ws, "GetCurrentProgramScene", [], cts.Token);
                name = (string?)scene?["currentProgramSceneName"];
                if (name is null) return Warn("OBS nennt keine Szene");
            }
            var shot = await Request(ws, "GetSourceScreenshot", new JsonObject
            {
                ["sourceName"] = name, ["imageFormat"] = "jpg", ["imageWidth"] = width, ["imageCompressionQuality"] = 70,
            }, cts.Token);
            var data = (string?)shot?["imageData"];
            if (data is null) return Warn($"OBS liefert kein Bild von \"{name}\" (GTASTREAM_OBS_SOURCE prüfen)");
            _warned = false;
            try { await ws.CloseAsync(WebSocketCloseStatus.NormalClosure, null, CancellationToken.None); } catch (WebSocketException) { }
            return Convert.FromBase64String(data[(data.IndexOf(',') + 1)..]);
        }
        catch (Exception e) when (e is WebSocketException or IOException or OperationCanceledException or FormatException
                                       or HttpRequestException or System.Text.Json.JsonException)
        {
            if (ct.IsCancellationRequested) throw;
            return Warn($"OBS nicht erreichbar ({url}): {e.Message}");
        }
    }

    /// <summary>obs-websocket 5: base64(sha256(base64(sha256(password + salt)) + challenge)).</summary>
    public static string AuthString(string password, string salt, string challenge)
    {
        var secret = Convert.ToBase64String(SHA256.HashData(Encoding.UTF8.GetBytes(password + salt)));
        return Convert.ToBase64String(SHA256.HashData(Encoding.UTF8.GetBytes(secret + challenge)));
    }

    private byte[]? Warn(string text)
    {
        if (!_warned) Console.WriteLine($"[bild] {text}. Viktor kommentiert ohne Bild weiter.");
        _warned = true;
        return null;
    }

    private static async Task<JsonObject?> Request(ClientWebSocket ws, string type, JsonObject data, CancellationToken ct)
    {
        var id = Guid.NewGuid().ToString("n");
        await Send(ws, 6, new JsonObject { ["requestType"] = type, ["requestId"] = id, ["requestData"] = data }, ct);
        while (true)
        {
            var m = await Receive(ws, ct);
            if (m is null) return null;
            if ((int?)m["op"] == 7 && (string?)m["d"]?["requestId"] == id)
                return (bool?)m["d"]?["requestStatus"]?["result"] == true ? m["d"]?["responseData"] as JsonObject : null;
        }
    }

    private static Task Send(ClientWebSocket ws, int op, JsonObject d, CancellationToken ct) =>
        ws.SendAsync(Encoding.UTF8.GetBytes(new JsonObject { ["op"] = op, ["d"] = d }.ToJsonString()), WebSocketMessageType.Text, true, ct);

    private static async Task<JsonObject?> Receive(ClientWebSocket ws, CancellationToken ct)
    {
        var buffer = new byte[256 * 1024];
        using var ms = new MemoryStream();
        WebSocketReceiveResult r;
        do
        {
            r = await ws.ReceiveAsync(buffer, ct);
            if (r.MessageType == WebSocketMessageType.Close) return null;
            ms.Write(buffer, 0, r.Count);
        } while (!r.EndOfMessage);
        return JsonNode.Parse(ms.ToArray()) as JsonObject;
    }
}
