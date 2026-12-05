using System.Diagnostics;

namespace GtaStream.Studio.Game;

/// <summary>
/// "Mission fehlgeschlagen": the game gives scripts no reliable signal for its fail screen (the mission flag stays on),
/// so a small helper looks at the GTA window (tools/gtactl.py failscreen: nearly black with red letters). Seen twice
/// in a row while the AI plays (or nobody is known to steer), it tells Viktor (event mission_failed) and presses "Neustart" 8 s
/// later (tools/gtactl.py key Return). GTASTREAM_RETRY_CMD=off turns it off.
/// </summary>
public sealed class MissionRetry(ModConnection mod, IGameAdapter game, string helper)
{
    public async Task RunForever(CancellationToken stop)
    {
        var hits = 0;
        var pausedFor = 0;
        // Matthias 5.12. (night): "wenn ihr die Mission zu oft wiederholen müsst, könnt ihr abbrechen". After
        // MaxRetries failures in a row (none more than 20 min apart) the fail screen stays until someone looks.
        var failures = new List<DateTimeOffset>();
        while (!stop.IsCancellationRequested)
        {
            // Every 2 s: a ringing phone only rings for a few seconds, so it must be caught quickly.
            try { await Task.Delay(TimeSpan.FromSeconds(2), stop); } catch (OperationCanceledException) { return; }
            // The game freezes its scripts on the fail screen, so the last known state counts, however old.
            // The mission flag already drops when the figure dies, and after a host restart there is no state at all:
            // the screen check alone decides, unless the last known mode says a human or the director is in charge.
            var mode = (string?)mod.LastState?["mode"];
            if (mode is "copilot" or "pause") { hits = 0; continue; }
            // Pause menu open for 20 s while the AI plays (focus loss, a stray key): close it, nobody is there.
            if ((bool?)mod.LastState?["flags"]?["paused"] == true) pausedFor += 2; else pausedFor = 0;
            if (pausedFor >= 20)
            {
                Console.WriteLine("[spiel] Pausenmenü offen: schließen");
                await Run("key Escape");
                pausedFor = 0;
                continue;
            }
            // Incoming call while the AI plays: answer it (Enter is the green button). Story calls start missions.
            // Incoming call: green and red button on the phone, Enter takes it (Matthias 30.11.; the in-game control
            // injection of the mod did not work). Once per call, then 20 s quiet.
            // The mod hears the ringtone (IS_PED_RINGTONE_PLAYING), independent of window size or fullscreen; the
            // buttons on screen stay as a second way (1.12.: fullscreen bars made the picture check miss Simeon).
            var ringing = (bool?)mod.LastState?["flags"]?["phoneRinging"] == true;
            if (ringing || await Run("incomingcall") == 0)
            {
                Console.WriteLine($"[spiel] Anruf: abnehmen (Enter, erkannt über {(ringing ? "Klingelton" : "Bild")})");
                await Run("key Return");
                // With the ringtone flag: check again in 4 s (it drops once the call runs); picture only: 20 s quiet.
                try { await Task.Delay(TimeSpan.FromSeconds(ringing ? 4 : 20), stop); } catch (OperationCanceledException) { return; }
                continue;
            }
            // The question whether to overwrite the autosave slot: Matthias said yes is always right.
            if (await Run("savescreen") == 0)
            {
                Console.WriteLine("[spiel] Speicherfrage: Ja");
                await Run("key Return");
                continue;
            }
            hits = await Run("failscreen") == 0 ? hits + 1 : 0;
            if (hits < 2) continue;
            hits = 0;
            var now = DateTimeOffset.UtcNow;
            if (failures.Count > 0 && now - failures[^1] > TimeSpan.FromMinutes(20)) failures.Clear();
            failures.Add(now);
            if (failures.Count > MaxRetries)
            {
                if (failures.Count == MaxRetries + 1)
                {
                    Console.WriteLine($"[spiel] Mission {MaxRetries}-mal hintereinander gescheitert: kein Neustart mehr, wartet auf Matthias");
                    mod.Raise(new ModEvent("mission_failed", [], now));
                }
                try { await Task.Delay(TimeSpan.FromSeconds(30), stop); } catch (OperationCanceledException) { return; }
                continue;
            }
            Console.WriteLine($"[spiel] Mission fehlgeschlagen erkannt ({failures.Count}. in Folge), Neustart in 8 s");
            mod.Raise(new ModEvent("mission_failed", [], DateTimeOffset.UtcNow));
            try { await Task.Delay(TimeSpan.FromSeconds(8), stop); } catch (OperationCanceledException) { return; }
            if ((string?)mod.LastState?["mode"] is not ("copilot" or "pause")) await Run("key Return");
            try { await Task.Delay(TimeSpan.FromSeconds(20), stop); } catch (OperationCanceledException) { return; }
        }
    }

    /// <summary>Failures in a row before the retry gives up (GTASTREAM_RETRY_MAX, default 30).</summary>
    public static int MaxRetries { get; } =
        int.TryParse(Environment.GetEnvironmentVariable("GTASTREAM_RETRY_MAX"), out var n) && n > 0 ? n : 30;

    private async Task<int> Run(string args)
    {
        try
        {
            using var p = Process.Start(new ProcessStartInfo("python3", $"-I {helper} {args}")
            {
                RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false,
            })!;
            await p.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(10));
            return p.ExitCode;
        }
        catch (Exception e) when (e is System.ComponentModel.Win32Exception or TimeoutException or InvalidOperationException)
        {
            Console.WriteLine($"[spiel] {helper} {args}: {e.Message}");
            return -1;
        }
    }
}
