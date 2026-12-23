using System.Text;
using System.Text.Json;

namespace TankGame.Central;

// Display names: 3-20 characters of ASCII letters, digits, spaces, '-', '_'
// and '.', starting with a letter or digit. Two names may not look alike
// (their keys match), and none may hold a word from the chat filter list.
public sealed class DisplayNames
{
    public const int MinLength = 3;
    public const int MaxLength = 20;

    private readonly List<(string Word, bool Prefix)> _words = [];

    public DisplayNames(IEnumerable<string> filterWords)
    {
        foreach (var raw in filterWords)
        {
            var prefix = raw.EndsWith('*');
            var key = Key(prefix ? raw[..^1] : raw);
            if (key.Length > 0)
                _words.Add((key, prefix));
        }
    }

    public int WordCount => _words.Count;

    public static DisplayNames FromFile(string path, ILogger logger)
    {
        if (path.Length == 0 || !File.Exists(path))
        {
            logger.LogWarning("No name filter list at '{Path}': display names are checked for look-alikes only", path);
            return new DisplayNames([]);
        }
        using var doc = JsonDocument.Parse(File.ReadAllText(path));
        var words = doc.RootElement.GetProperty("words").EnumerateArray().Select(w => w.GetString() ?? "");
        var names = new DisplayNames(words);
        logger.LogInformation("Name filter: {Count} words from {Path}", names.WordCount, path);
        return names;
    }

    // Spaces collapsed and trimmed; null when it breaks the rules (*why says which).
    public string? Clean(string? name, out string why)
    {
        why = "";
        var text = string.Join(' ', (name ?? "").Split(' ', StringSplitOptions.RemoveEmptyEntries));
        if (text.Length is < MinLength or > MaxLength)
        {
            why = $"Names are {MinLength} to {MaxLength} characters.";
            return null;
        }
        if (!text.All(c => char.IsAsciiLetterOrDigit(c) || c is ' ' or '-' or '_' or '.'))
        {
            why = "Names use letters, digits, spaces, '-', '_' and '.'.";
            return null;
        }
        if (!char.IsAsciiLetterOrDigit(text[0]))
        {
            why = "Names start with a letter or digit.";
            return null;
        }
        if (Key(text).Length < 2)
        {
            why = "Names need at least two letters or digits.";
            return null;
        }
        if (Offensive(text))
        {
            why = "That name isn't allowed.";
            return null;
        }
        return text;
    }

    // What a name looks like: lower case, separators dropped, digits and
    // letters that pass for others folded together, repeats collapsed.
    // "Alice", "A1ice", "a l i c e" and "ALLICE" share a key.
    public static string Key(string name)
    {
        var folded = new StringBuilder();
        foreach (var raw in name.ToLowerInvariant())
        {
            var c = raw switch
            {
                '0' => 'o', '1' or 'i' or '|' or '!' => 'l', '3' => 'e', '4' or '@' => 'a', '5' or '$' => 's',
                '7' => 't', '8' => 'b', '9' => 'g', '2' => 'z', '6' => 'b',
                _ => raw,
            };
            if (char.IsAsciiLetter(c))
                folded.Append(c);
        }
        var text = folded.ToString().Replace("rn", "m").Replace("vv", "w").Replace("cl", "d");
        var key = new StringBuilder();
        foreach (var c in text)
            if (key.Length == 0 || key[^1] != c)
                key.Append(c);
        return key.ToString();
    }

    // Words of four letters or more are caught anywhere in the name; shorter
    // ones only as a whole part of it ("Ass", "big_ass", not "Class").
    public bool Offensive(string name)
    {
        var whole = Key(name);
        var parts = name.Split([' ', '-', '_', '.'], StringSplitOptions.RemoveEmptyEntries).Select(Key).ToList();
        foreach (var (word, prefix) in _words)
        {
            if (word.Length >= 4 && whole.Contains(word, StringComparison.Ordinal))
                return true;
            foreach (var part in parts)
                if (part == word || (prefix && part.StartsWith(word, StringComparison.Ordinal)))
                    return true;
        }
        return false;
    }
}
