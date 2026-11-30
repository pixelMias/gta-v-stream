using System.Diagnostics;
using System.Net.Http.Json;

namespace GtaStream.Studio.Voice;

public sealed record Speech(byte[] Audio, string ContentType, string Engine);

/// <summary>Who speaks: the showrunner (director, female voice) or the AI player (male Let's Player voice).</summary>
public enum Speaker { Showrunner, Player }

/// <summary>Turns one line of a figure into audio. Null = no voice right now (the text still shows as subtitle).</summary>
public interface ITts
{
    /// <param name="speed">Speaking rate, 1 = normal; the AI player talks faster when things get wild (0.7 to 1.2).</param>
    Task<Speech?> Speak(string text, Speaker speaker, CancellationToken ct, double speed = 1.0);
}

public sealed class NoTts : ITts
{
    public Task<Speech?> Speak(string text, Speaker speaker, CancellationToken ct, double speed = 1.0) => Task.FromResult<Speech?>(null);
}

/// <summary>
/// Premium voice (concept, section 4b). One ElevenLabs voice per speaker; a speaker without a voice gets null, so the
/// hybrid falls back to Piper for it. Stability null = the voice's own setting.
/// </summary>
public sealed class ElevenLabsTts(HttpClient http, string apiKey, IReadOnlyDictionary<Speaker, string> voices, string model,
    double? stability = null) : ITts
{
    public async Task<Speech?> Speak(string text, Speaker speaker, CancellationToken ct, double speed = 1.0)
    {
        if (!voices.TryGetValue(speaker, out var voiceId)) return null;
        using var req = new HttpRequestMessage(HttpMethod.Post,
            $"https://api.elevenlabs.io/v1/text-to-speech/{Uri.EscapeDataString(voiceId)}?output_format=mp3_44100_128");
        req.Headers.Add("xi-api-key", apiKey);
        req.Content = JsonContent.Create(Body(text, model, stability, speed));
        using var res = await http.SendAsync(req, ct);
        if (!res.IsSuccessStatusCode)
        {
            var detail = await res.Content.ReadAsStringAsync(ct);
            Console.WriteLine($"[stimme] ElevenLabs HTTP {(int)res.StatusCode} ({model}): {detail[..Math.Min(detail.Length, 300)]}");
            return null;
        }
        CostMeter.Tts("elevenlabs", text.Length);
        return new Speech(await res.Content.ReadAsByteArrayAsync(ct), "audio/mpeg", "elevenlabs");
    }

    /// <summary>Request body. Eleven v3 only takes stability 0, 0.5 or 1 (Creative, Natural, Robust): snap to the nearest.</summary>
    public static Dictionary<string, object> Body(string text, string model, double? stability, double speed = 1.0)
    {
        var body = new Dictionary<string, object> { ["text"] = text, ["model_id"] = model, ["language_code"] = "de" };
        var settings = new Dictionary<string, object>();
        if (stability is { } st)
        {
            st = Math.Clamp(st, 0, 1);
            if (model.StartsWith("eleven_v3", StringComparison.Ordinal)) st = Math.Round(st * 2, MidpointRounding.AwayFromZero) / 2;
            settings["stability"] = st;
        }
        if (Math.Abs(speed - 1.0) > 0.01) settings["speed"] = Math.Round(Math.Clamp(speed, 0.7, 1.2), 2);   // ElevenLabs range
        if (settings.Count > 0) body["voice_settings"] = settings;
        return body;
    }

    /// <summary>Voices from the environment. ELEVENLABS_VOICE_ID is the old single voice and stands in for the showrunner.</summary>
    public static Dictionary<Speaker, string> VoicesFrom(Func<string, string?> env)
    {
        var voices = new Dictionary<Speaker, string>();
        if ((env("ELEVENLABS_VOICE_SHOWRUNNER") ?? env("ELEVENLABS_VOICE_ID")) is { } sr) voices[Speaker.Showrunner] = sr;
        if (env("ELEVENLABS_VOICE_PLAYER") is { } pl) voices[Speaker.Player] = pl;
        return voices;
    }

    /// <summary>"0.3" or "0,3" → 0.3; empty or unreadable → null (voice default).</summary>
    public static double? ParseStability(string? s) =>
        double.TryParse((s ?? "").Trim().Replace(',', '.'), System.Globalization.NumberStyles.Float,
            System.Globalization.CultureInfo.InvariantCulture, out var v) ? Math.Clamp(v, 0, 1) : null;
}

/// <summary>Local voice on the CPU (Piper, e.g. Thorsten). Free, used at night and as fallback.</summary>
public sealed class PiperTts(string piperPath, string voiceModel, string? playerVoiceModel = null) : ITts
{
    public async Task<Speech?> Speak(string text, Speaker speaker, CancellationToken ct, double speed = 1.0)
    {
        var model = speaker == Speaker.Player && playerVoiceModel is not null ? playerVoiceModel : voiceModel;
        var file = Path.Combine(Path.GetTempPath(), $"gtastream-{Guid.NewGuid():n}.wav");
        try
        {
            var psi = new ProcessStartInfo(piperPath)
            {
                RedirectStandardInput = true, RedirectStandardError = true, RedirectStandardOutput = true, UseShellExecute = false,
            };
            psi.ArgumentList.Add("--model"); psi.ArgumentList.Add(model);
            psi.ArgumentList.Add("--output_file"); psi.ArgumentList.Add(file);
            if (Math.Abs(speed - 1.0) > 0.01)
            {
                psi.ArgumentList.Add("--length_scale");   // Piper: smaller = faster
                psi.ArgumentList.Add((1.0 / Math.Clamp(speed, 0.7, 1.3)).ToString("0.00", System.Globalization.CultureInfo.InvariantCulture));
            }
            using var p = Process.Start(psi)!;
            await p.StandardInput.WriteLineAsync(text.AsMemory(), ct);
            p.StandardInput.Close();
            _ = p.StandardOutput.ReadToEndAsync(ct);
            var err = p.StandardError.ReadToEndAsync(ct);
            await p.WaitForExitAsync(ct);
            if (p.ExitCode != 0 || !File.Exists(file))
            {
                Console.WriteLine($"[stimme] Piper Fehler {p.ExitCode}: {(await err).Trim()}");
                return null;
            }
            return new Speech(await File.ReadAllBytesAsync(file, ct), "audio/wav", "piper");
        }
        finally
        {
            try { File.Delete(file); } catch (IOException) { }
        }
    }
}

/// <summary>
/// Premium voice during the given local hours (concept: ElevenLabs about 4 h in the evening), local voice otherwise
/// and whenever the premium voice fails.
/// </summary>
public sealed class HybridTts(ITts? premium, ITts? local, int fromHour, int toHour, TimeProvider time) : ITts
{
    public bool PremiumNow()
    {
        var h = time.GetLocalNow().Hour;
        return fromHour <= toHour ? h >= fromHour && h < toHour : h >= fromHour || h < toHour;
    }

    public async Task<Speech?> Speak(string text, Speaker speaker, CancellationToken ct, double speed = 1.0)
    {
        if (premium is not null && PremiumNow())
        {
            try
            {
                var s = await premium.Speak(text, speaker, ct, speed);
                if (s is not null) return s;
            }
            catch (Exception e) when (!ct.IsCancellationRequested) { Console.WriteLine($"[stimme] Premium-Stimme nicht erreichbar: {e.Message}"); }
        }
        return local is null ? null : await local.Speak(text, speaker, ct, speed);
    }

    /// <summary>"18-22" → (18, 22); anything else → evening default.</summary>
    public static (int From, int To) ParseHours(string? s)
    {
        var parts = (s ?? "").Split('-', StringSplitOptions.TrimEntries);
        return parts.Length == 2 && int.TryParse(parts[0], out var a) && int.TryParse(parts[1], out var b) && a is >= 0 and <= 24 && b is >= 0 and <= 24
            ? (a, b) : (18, 22);
    }
}
