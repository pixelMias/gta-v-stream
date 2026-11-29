using System.Diagnostics;

namespace GtaStream.Studio.Game;

/// <summary>
/// "Mission fehlgeschlagen": the game gives scripts no reliable signal for its fail screen (the mission flag stays on),
/// so a small helper looks at the GTA window (tools/gtactl.py failscreen: nearly black with red letters). Seen twice
/// in a row during a mission while the AI plays, it tells Viktor (event mission_failed) and presses "Neustart" 8 s
/// later (tools/gtactl.py key Return). GTASTREAM_RETRY_CMD=off turns it off.
/// </summary>
public sealed class MissionRetry(ModConnection mod, IGameAdapter game, string helper)
{
    public async Task RunForever(CancellationToken stop)
    {
        var hits = 0;
        while (!stop.IsCancellationRequested)
        {
            try { await Task.Delay(TimeSpan.FromSeconds(3), stop); } catch (OperationCanceledException) { return; }
            // The game freezes its scripts on the fail screen, so the last known state counts, however old.
            var last = mod.LastState;
            var mission = (bool?)last?["flags"]?["mission"] == true;
            var aiDrives = (string?)last?["mode"] == "autopilot";
            if (!mod.IsConnected || !mission || !aiDrives) { hits = 0; continue; }
            hits = await Run("failscreen") == 0 ? hits + 1 : 0;
            if (hits < 2) continue;
            hits = 0;
            Console.WriteLine("[spiel] Mission fehlgeschlagen erkannt, Neustart in 8 s");
            mod.Raise(new ModEvent("mission_failed", [], DateTimeOffset.UtcNow));
            try { await Task.Delay(TimeSpan.FromSeconds(8), stop); } catch (OperationCanceledException) { return; }
            if ((string?)mod.LastState?["mode"] == "autopilot") await Run("key Return");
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
