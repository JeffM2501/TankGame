namespace TankGame.Central;

// Sliding-window limits per address or per account for things that aren't
// one request each (new accounts, server applications, claims, joins). Kept
// in memory only, so no addresses are stored; a restart forgets them, which
// is fine for limits measured in minutes to a day.
public sealed class AbuseLimits(TimeProvider? time = null)
{
    private readonly TimeProvider _time = time ?? TimeProvider.System;
    private readonly Lock _lock = new();
    private readonly Dictionary<(string Bucket, string Key), Queue<DateTimeOffset>> _windows = new();
    private DateTimeOffset _nextSweep = DateTimeOffset.MinValue;

    // True (and counted) if fewer than `limit` were taken in the last `window`.
    public bool TryTake(string bucket, string key, int limit, TimeSpan window)
    {
        var now = _time.GetUtcNow();
        lock (_lock)
        {
            Sweep(now, window);
            if (!_windows.TryGetValue((bucket, key), out var times))
                _windows[(bucket, key)] = times = new Queue<DateTimeOffset>();
            while (times.Count > 0 && now - times.Peek() >= window)
                times.Dequeue();
            if (times.Count >= limit)
                return false;
            times.Enqueue(now);
            return true;
        }
    }

    // Now and then, drops keys with nothing left in a day-long window.
    private void Sweep(DateTimeOffset now, TimeSpan window)
    {
        if (now < _nextSweep)
            return;
        _nextSweep = now + TimeSpan.FromMinutes(10);
        var keep = TimeSpan.FromDays(1) > window ? TimeSpan.FromDays(1) : window;
        foreach (var (key, times) in _windows.ToList())
            if (times.Count == 0 || now - times.Last() >= keep)
                _windows.Remove(key);
    }

    public static string Address(HttpContext http) => http.Connection.RemoteIpAddress?.ToString() ?? "unknown";
}
