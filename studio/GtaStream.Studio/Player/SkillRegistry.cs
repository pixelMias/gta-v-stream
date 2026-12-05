namespace GtaStream.Studio.Player;

/// <summary>
/// One command the AI player can give the mod (Entscheidungskern, section 3.2). The description is the one sentence
/// the model reads; the precondition decides whether the model sees the skill at all. A goto also filters the places.
/// </summary>
public sealed record Skill(
    string Name,
    string Description,
    Func<Situation, bool> Precondition,
    Func<Situation, (string Id, string Name), bool>? PlaceFilter = null);

/// <summary>What the model may choose right now: skills (without the fallback) and the places a goto may use.</summary>
public sealed record SkillOptions(IReadOnlyList<Skill> Skills, IReadOnlyList<(string Id, string Name)> Places)
{
    public IReadOnlyList<string> Names => Skills.Select(s => s.Name).ToList();
}

/// <summary>
/// The skills with their preconditions. Most bad decisions were options the model should never have seen: the rules
/// that used to drop a command afterwards (PlayerLimits.Sanitize) now keep it out of the prompt.
/// </summary>
public sealed class SkillRegistry(IReadOnlyList<Skill> skills)
{
    /// <summary>Always available: no new command, the mod keeps doing what it does (or follows the mission).</summary>
    public const string Fallback = "none";
    public const string FallbackDescription = "weitermachen wie bisher, das Spiel fährt weiter oder folgt der Mission";

    /// <summary>On foot a goto only works up to about 300 m (mod answers too_far_on_foot).</summary>
    public const double MaxWalkM = 300;

    public IReadOnlyList<Skill> Skills { get; } = skills;

    public Skill? Get(string name) => Skills.FirstOrDefault(s => s.Name == name);

    public static SkillRegistry Default { get; } = new(
    [
        new("goto", "zu einem Ort aus der Liste fahren oder laufen (place = Ort-ID, style careful/normal/reckless)",
            // Journal: in a mission only back to the objective; flee or wander would lose Lamar and fail it.
            // 5.12.: in a mission the mod follows the objective itself and answers goto objective with mission_default
            // (an hour of rejected gotos). Only offered to get back to the mission while an own command runs.
            s => !s.Mission || s.RunningTask is not null,
            (s, place) =>
                (!s.Mission || place.Id == "objective") &&
                // On foot only places with a known distance under 300 m (5.12.: "goto franklin" on foot was offered,
                // the mod answered too_far_on_foot; the fixed places from hello carry no distance).
                (s.InVehicle || DistanceOf(s, place.Id) is { } d && d <= MaxWalkM)),
        new("fight", "dich wehren, gegen den nächsten Gegner kämpfen",
            // Night 29./30.11.: "fight" every minute with nobody around. Only with an attacker or an enemy objective.
            // 5.12. "Komplikationen": fight against the unarmed gardener who had noticed him failed the mission in
            // 6 s. While the mod sneaks or the target carries no gun, the mod's own takedown does the job.
            s => s.Combat && !(s.Mission && (s.Stealth || (s.ObjectiveKind == "person" && !s.ObjectiveArmed)))),
        new("enter_vehicle", "ins nächste Auto steigen (in einer Mission: das Missionsfahrzeug)",
            // In a mission only to chase a fleeing enemy; otherwise the mod gets into the mission car by itself.
            s => !s.InVehicle && (!s.Mission || (s.ObjectiveKind == "person" && s.ObjectiveHostile))),
        new("flee", "vor der Polizei fliehen", s => s.Wanted > 0 && !s.Mission),
        new("wander", "herumfahren oder herumlaufen (style)", s => !s.Mission),
        new("idle", "kurz Pause machen (seconds)", s => !s.Mission),
        new("stop", "anhalten", s => s.InVehicle && !s.Mission),
        // exit_vehicle is deliberately missing: journal 30.11., getting out at the pier ended in fights and deaths,
        // and missions get the figure out by themselves (mission.hint exit).
    ]);

    private static double? DistanceOf(Situation s, string placeId) => placeId switch
    {
        "objective" => s.ObjectiveDistM,
        "next_mission" => s.NextMissionDistM,
        _ => null,
    };

    /// <summary>
    /// The skills whose precondition holds now and that the mod offers (hello.commands). A precondition that throws
    /// means: not available. Nothing at all outside autopilot/quiet or while dead: then only the fallback remains.
    /// </summary>
    public SkillOptions Available(Situation s, IReadOnlyCollection<string> modCommands, IReadOnlyList<(string Id, string Name)> places)
    {
        if (!s.CanCommand) return new([], []);
        var result = new List<Skill>();
        IReadOnlyList<(string Id, string Name)> gotoPlaces = [];
        foreach (var skill in Skills)
        {
            if (!modCommands.Contains(skill.Name)) continue;
            try
            {
                if (!skill.Precondition(s)) continue;
                if (skill.PlaceFilter is { } filter)
                {
                    var allowed = places.Where(p => filter(s, p)).ToList();
                    if (allowed.Count == 0) continue;
                    gotoPlaces = allowed;
                }
            }
            catch (Exception e)
            {
                Console.WriteLine($"[spieler] Vorbedingung {skill.Name} fehlgeschlagen ({e.GetType().Name}): nicht wählbar");
                continue;
            }
            result.Add(skill);
        }
        return new(result, gotoPlaces);
    }
}
