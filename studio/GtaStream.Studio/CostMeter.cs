using System.Text.Json;
using System.Text.Json.Nodes;
using Anthropic.Models.Messages;

namespace GtaStream.Studio;

/// <summary>
/// Counts what the stream costs per day: tokens of every Claude call (from the API's usage numbers) and characters
/// sent to ElevenLabs. Running totals for today in costs/YYYY-MM-DD.json (rewritten after every call), dollar values
/// from the list prices of the models in use. One line per hour in the log.
/// </summary>
public static class CostMeter
{
    // $ per million tokens: input, output, cache read (Claude price list, Nov 2026).
    private static readonly (string Prefix, double In, double Out, double CacheRead)[] Prices =
    [
        ("claude-haiku-5-5", 0.10, 0.50, 0.01),
        ("claude-sonnet-5-5", 2.00, 10.00, 0.10),
        ("claude-opus-5-5", 4.00, 20.00, 0.20),
    ];

    private static readonly object Lock = new();
    private static string Dir = "costs";
    private static string _day = "";
    private static JsonObject _today = [];
    private static DateTime _lastLog = DateTime.MinValue;

    public static void Init(string dir) { lock (Lock) Dir = dir; }

    /// <summary>One Claude call. Purpose: "spieler", "regie", "bild", "bildtext", "dialog".</summary>
    public static void Claude(string purpose, string model, Message response)
    {
        try
        {
            var u = response.Usage;
            long input = u.InputTokens, output = u.OutputTokens, cacheRead = u.CacheReadInputTokens ?? 0, cacheWrite = u.CacheCreationInputTokens ?? 0;
            var p = Prices.FirstOrDefault(x => model.StartsWith(x.Prefix, StringComparison.Ordinal));
            if (p.Prefix is null) p = Prices[0];
            // Cache writes cost 1.25x input; close enough for a daily overview.
            var dollars = (input * p.In + cacheWrite * p.In * 1.25 + output * p.Out + cacheRead * p.CacheRead) / 1_000_000;
            Add($"claude.{purpose}", calls: 1, tokensIn: input + cacheRead + cacheWrite, tokensOut: output, dollars: dollars);
        }
        catch (Exception e) when (e is not OutOfMemoryException) { Console.WriteLine($"[kosten] Zählfehler: {e.Message}"); }
    }

    /// <summary>One line sent to a TTS engine; ElevenLabs bills roughly one credit per character.</summary>
    public static void Tts(string engine, int characters) => Add($"tts.{engine}", calls: 1, characters: characters);

    private static void Add(string key, long calls = 0, long tokensIn = 0, long tokensOut = 0, double dollars = 0, long characters = 0)
    {
        lock (Lock)
        {
            var day = DateTime.Now.ToString("yyyy-MM-dd");
            if (day != _day) { _day = day; _today = Load(day); }
            var e = _today[key] as JsonObject ?? new JsonObject();
            e["calls"] = ((long?)e["calls"] ?? 0) + calls;
            if (tokensIn > 0 || tokensOut > 0)
            {
                e["tokensIn"] = ((long?)e["tokensIn"] ?? 0) + tokensIn;
                e["tokensOut"] = ((long?)e["tokensOut"] ?? 0) + tokensOut;
                e["dollars"] = Math.Round(((double?)e["dollars"] ?? 0) + dollars, 4);
            }
            if (characters > 0) e["characters"] = ((long?)e["characters"] ?? 0) + characters;
            _today[key] = e;
            try
            {
                Directory.CreateDirectory(Dir);
                File.WriteAllText(Path.Combine(Dir, day + ".json"), _today.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
            }
            catch (IOException) { }
            if (DateTime.Now - _lastLog > TimeSpan.FromHours(1))
            {
                _lastLog = DateTime.Now;
                Console.WriteLine($"[kosten] heute bisher: {Summary()}");
            }
        }
    }

    /// <summary>"Claude 0,42 $ (1.234 Aufrufe), ElevenLabs 3.456 Zeichen" for today.</summary>
    public static string Summary()
    {
        lock (Lock)
        {
            double dollars = 0; long calls = 0, chars = 0;
            foreach (var (k, v) in _today)
            {
                if (k.StartsWith("claude.")) { dollars += (double?)v?["dollars"] ?? 0; calls += (long?)v?["calls"] ?? 0; }
                if (k == "tts.elevenlabs") chars += (long?)v?["characters"] ?? 0;
            }
            return $"Claude {dollars:0.00} $ ({calls} Aufrufe), ElevenLabs {chars} Zeichen";
        }
    }

    private static JsonObject Load(string day)
    {
        try { return JsonNode.Parse(File.ReadAllText(Path.Combine(Dir, day + ".json"))) as JsonObject ?? []; }
        catch (Exception e) when (e is IOException or JsonException) { return []; }
    }
}
