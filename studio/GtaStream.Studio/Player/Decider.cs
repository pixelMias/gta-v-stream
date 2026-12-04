namespace GtaStream.Studio.Player;

/// <summary>
/// The decision core (Entscheidungskern, section 3.3). The context already holds only the skills whose precondition
/// holds (<see cref="SkillRegistry.Available"/>). Order: LLM, one retry with the error, the rules, the fallback.
/// With no real choice the skill is fixed without the LLM; the LLM is then only asked for a line if one is due.
/// An LLM that hangs or fails never blocks the player: after the timeout the rules decide.
/// </summary>
public sealed class Decider(IPlayerBrain? llm, IPlayerBrain rules, TimeSpan timeout) : IPlayerBrain
{
    public async Task<PlayerDecision?> Decide(PlayerContext c, CancellationToken ct)
    {
        if (c.Commands.Count == 0)
        {
            // Only "none" is possible (copilot, pause, dead, or nothing fits): no choice to make.
            PlayerDecision? text = null;
            if (c.WantSpeech)
            {
                if (llm is not null) text = (await Ask(llm, c with { TextOnly = true }, ct)).Decision;
                text ??= await rules.Decide(c, ct);
            }
            return (text ?? Empty) with { Command = null, Source = "only_option" };
        }

        if (llm is not null)
        {
            var (first, failed) = await Ask(llm, c, ct);
            var error = Check(first, c);
            if (error is null) return first! with { Source = "llm" };
            // A timeout or an API error is not retried: that would block the player twice as long.
            if (!failed)
            {
                Console.WriteLine($"[spieler] Antwort ungültig ({error}), zweiter Versuch");
                var (second, _) = await Ask(llm, c with { Correction = error }, ct);
                if (Check(second, c) is null) return second! with { Source = "llm_retry" };
            }
        }

        var ruled = await rules.Decide(c, ct);
        if (ruled is not null && Check(ruled, c) is null) return ruled with { Source = "rules" };
        return (ruled ?? Empty) with { Command = null, Source = "fallback" };
    }

    private static readonly PlayerDecision Empty = new(null, null, null, null, "fallback");

    /// <summary>The LLM with a timeout. Failed = timeout or exception (not: an answer of the wrong shape).</summary>
    private async Task<(PlayerDecision? Decision, bool Failed)> Ask(IPlayerBrain brain, PlayerContext c, CancellationToken ct)
    {
        try
        {
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(timeout);
            // WaitAsync: a brain that ignores its token still cannot hold the player longer than the timeout.
            return (await brain.Decide(c, cts.Token).WaitAsync(cts.Token), false);
        }
        catch (Exception e) when (e is not OperationCanceledException || !ct.IsCancellationRequested)
        {
            Console.WriteLine($"[spieler] LLM nicht nutzbar ({e.GetType().Name}), Regeln statt LLM");
            return (null, true);
        }
    }

    /// <summary>Null if the decision only uses what is available now, else the reason (German, for the retry prompt).</summary>
    public static string? Check(PlayerDecision? d, PlayerContext c)
    {
        if (d is null) return "keine gültige JSON-Antwort im verlangten Format";
        if (d.Command is not { } cmd) return null;
        if (!c.Commands.Contains(cmd.Cmd))
            return $"Befehl {cmd.Cmd} ist gerade nicht wählbar. Wählbar sind nur: {string.Join(", ", c.Commands.Append(SkillRegistry.Fallback))}";
        if (cmd.Cmd == "goto" && (cmd.Place is null || !c.Places.Any(p => p.Id == cmd.Place)))
            return $"goto braucht einen dieser Orte: {string.Join(", ", c.Places.Select(p => p.Id))}";
        return null;
    }
}
