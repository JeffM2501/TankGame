using System.Collections.Concurrent;

namespace TankGame.Central;

// What a browser opens the friends socket with, as it can't send the bearer
// token there and an address is no place for it. A ticket stands for the access
// token it was asked with, once, for some seconds; it is no better than that
// token, which is checked again when the ticket is used. Kept in memory: the
// service is one process, and a lost ticket only means asking for another.
public sealed class SocketTickets(CentralOptions options)
{
    private readonly ConcurrentDictionary<string, (string AccessToken, DateTimeOffset Ends)> _live = new();

    public string New(string accessToken)
    {
        var now = DateTimeOffset.UtcNow;
        foreach (var (old, entry) in _live)
            if (entry.Ends <= now || entry.AccessToken == accessToken) // one for each session
                _live.TryRemove(old, out _);
        var ticket = Tokens.New();
        _live[ticket] = (accessToken, now.AddSeconds(options.SocketTicketSeconds));
        return ticket;
    }

    // The access token it stands for, or null.
    public string? Take(string ticket) =>
        _live.TryRemove(ticket, out var entry) && entry.Ends > DateTimeOffset.UtcNow ? entry.AccessToken : null;
}
