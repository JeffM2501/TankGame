using System.Text;

namespace TankGame.Central;

// Untrusted chat text made safe to relay: the same rules as the game's
// cleanText (src/game/Chat.cpp). Control, invisible and direction-changing
// characters are dropped, every kind of space becomes one ASCII space, runs
// of spaces collapse, the ends are trimmed, at most two combining marks
// follow a letter, and at most MaxLength code points are kept. Word
// filtering is left to the receiving game client, by its own setting.
public static class ChatText
{
    public const int MaxLength = 200; // code points (net::MAX_CHAT_LENGTH)

    private static bool IsSpace(int c) =>
        c is 0x09 or 0x0A or 0x0D or 0x20 or 0x85 or 0xA0 or 0x1680 or 0x2028 or 0x2029 or 0x202F or 0x205F or 0x3000 ||
        c is >= 0x2000 and <= 0x200A;

    private static bool IsHidden(int c) =>
        c < 0x20 || c is >= 0x7F and <= 0x9F || c is 0xAD or 0x34F or 0x61C or 0x115F or 0x1160 or 0x17B4 or 0x17B5 ||
        c is >= 0x180B and <= 0x180F || c is >= 0x200B and <= 0x200F || c is >= 0x202A and <= 0x202E ||
        c is >= 0x2060 and <= 0x206F || c is 0x3164 or 0xFEFF or 0xFFA0 || c is >= 0xFE00 and <= 0xFE0F ||
        c is >= 0xFFF0 and <= 0xFFFB || (c & 0xFFFE) == 0xFFFE || c is >= 0xFDD0 and <= 0xFDEF ||
        c is >= 0xE0000 and <= 0xE007F || c is >= 0xE0100 and <= 0xE01EF;

    private static bool IsCombining(int c) =>
        c is >= 0x300 and <= 0x36F || c is >= 0x1AB0 and <= 0x1AFF || c is >= 0x1DC0 and <= 0x1DFF ||
        c is >= 0x20D0 and <= 0x20FF || c is >= 0xFE20 and <= 0xFE2F;

    public static string Clean(string? text, int maxLength = MaxLength)
    {
        var output = new StringBuilder();
        var count = 0;
        var combining = 0;
        var pendingSpace = false;
        foreach (var rune in (text ?? "").EnumerateRunes())
        {
            if (count >= maxLength)
                break;
            var c = rune.Value;
            if (c == 0xFFFD) // what invalid text decodes to
                continue;
            if (IsSpace(c))
            {
                pendingSpace = output.Length > 0;
                combining = 0;
                continue;
            }
            if (IsHidden(c))
                continue;
            if (IsCombining(c))
            {
                if (++combining > 2)
                    continue;
            }
            else
            {
                combining = 0;
            }
            if (count + (pendingSpace ? 2 : 1) > maxLength)
                break;
            if (pendingSpace)
            {
                output.Append(' ');
                ++count;
                pendingSpace = false;
            }
            output.Append(rune.ToString());
            ++count;
        }
        return output.ToString();
    }
}
