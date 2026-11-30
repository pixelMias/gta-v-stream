using System.Text.Json.Nodes;

namespace GtaStream.Studio.Player;

/// <summary>
/// Cheat sheets for the story missions (Player/missions.json, summarised from walkthroughs): steps and traps per
/// mission, found by the title the game shows at mission start (German or English, loosely matched).
/// </summary>
public sealed class MissionNotes
{
    private readonly List<(string[] Names, string Text)> _missions = [];

    public int Count => _missions.Count;

    public static MissionNotes Load(string path)
    {
        var notes = new MissionNotes();
        if (!File.Exists(path)) return notes;
        if (JsonNode.Parse(File.ReadAllText(path)) is not JsonArray list) return notes;
        foreach (var m in list.OfType<JsonObject>())
        {
            var names = new[] { (string?)m["name_de"], (string?)m["name_en"] }.OfType<string>().Select(Norm).Where(n => n.Length > 0).ToArray();
            var steps = (m["steps"] as JsonArray)?.Select(s => (string?)s).OfType<string>() ?? [];
            var traps = (m["traps"] as JsonArray)?.Select(s => (string?)s).OfType<string>() ?? [];
            var text = $"Ablauf: {string.Join(" → ", steps)}. Fallen: {string.Join(" ", traps)}";
            if (names.Length > 0) notes._missions.Add((names, text));
        }
        return notes;
    }

    /// <summary>Notes for a title read from the screen, or null.</summary>
    public string? Find(string title)
    {
        var t = Norm(title);
        if (t.Length < 3) return null;
        foreach (var (names, text) in _missions)
            if (names.Any(n => n == t || n.Contains(t) || t.Contains(n))) return text;
        return null;
    }

    private static string Norm(string? s) =>
        new string((s ?? "").ToLowerInvariant().Where(char.IsLetterOrDigit).ToArray());
}
