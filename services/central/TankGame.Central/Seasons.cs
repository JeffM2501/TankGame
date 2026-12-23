namespace TankGame.Central;

// Seasons are fixed windows: calendar quarters in UTC (Phase 9 milestone 5;
// milestone 6 keeps stats and ranks on the same windows). A season's id is
// "2026-Q4"; game servers learn the current one from heartbeat replies and
// reset their DM contact lists when it changes.
public sealed record Season(string Id, DateTimeOffset Starts, DateTimeOffset Ends)
{
    public static Season At(DateTimeOffset when)
    {
        var utc = when.ToUniversalTime();
        var quarter = (utc.Month - 1) / 3;
        var starts = new DateTimeOffset(utc.Year, quarter * 3 + 1, 1, 0, 0, 0, TimeSpan.Zero);
        return new Season($"{utc.Year}-Q{quarter + 1}", starts, starts.AddMonths(3));
    }

    public static Season Current() => At(DateTimeOffset.UtcNow);
}
