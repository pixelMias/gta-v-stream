using GtaStream.Studio.Overlay;
using GtaStream.Studio.Voice;

namespace GtaStream.Studio.Player;

/// <summary>The AI player in the overlay: goal and thought in its panel, its lines with its own voice.</summary>
public sealed class OverlayPlayerOutput(OverlayHub hub, string name) : IPlayerOutput
{
    public Task Thought(string? goal, string? thought) => hub.PlayerMind(name, goal, thought);
    public Task Speak(string text, double speed) => hub.Say(text, Speaker.Player, speed);
}
