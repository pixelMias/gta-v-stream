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
        var phoneTries = 0;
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
            // Night 29./30.11.: Enter alone did not take the call, 584 presses. Try Enter and Up in turn, at most 4
            // times per ringing, then leave the phone alone until it is gone.
            var ringing = (bool?)mod.State?["flags"]?["phoneRinging"] == true;
            if (!ringing) phoneTries = 0;
            if (ringing && phoneTries < 4)
            {
                // Up opened the contacts list (morning 30.11.), so only Enter, held longer than a tap: the phone
                // reads its select button per frame and a 80 ms tap was missed.
                phoneTries++;
                Console.WriteLine("[spiel] Anruf: abnehmen (Enter gehalten)");
                await Run("hold Return 0.3");
                try { await Task.Delay(TimeSpan.FromSeconds(5), stop); } catch (OperationCanceledException) { return; }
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
            Console.WriteLine("[spiel] Mission fehlgeschlagen erkannt, Neustart in 8 s");
            mod.Raise(new ModEvent("mission_failed", [], DateTimeOffset.UtcNow));
            try { await Task.Delay(TimeSpan.FromSeconds(8), stop); } catch (OperationCanceledException) { return; }
            if ((string?)mod.LastState?["mode"] is not ("copilot" or "pause")) await Run("key Return");
            try { await Task.Delay(TimeSpan.FromSeconds(20), stop); } catch (OperationCanceledException) { return; }
        }
    }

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
