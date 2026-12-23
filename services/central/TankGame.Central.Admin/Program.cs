using TankGame.Central;

// The central service's admin tool. It talks straight to the database, so it
// runs where the database can be reached (the service's own host, or through
// an SSH tunnel) and there are no admin endpoints on the internet at all.
//
//   tankgame-admin [--db CONNECTION] servers [unclaimed|pending|approved|refused|revoked]
//   tankgame-admin [--db CONNECTION] approve|refuse|revoke SERVER_ID
//   tankgame-admin [--db CONNECTION] official SERVER_ID on|off
//   tankgame-admin [--db CONNECTION] rotate-ticket-key
//   tankgame-admin [--db CONNECTION] recalculate SEASON
//
// Revoking a server (or approving it again) recalculates the ranks of every
// season it has results in.
//
// The connection string comes from --db or TANKGAME_ADMIN_DB (passwords from
// the PostgreSQL password file, not the command line).

var rest = new List<string>(args);
string? connection = Environment.GetEnvironmentVariable("TANKGAME_ADMIN_DB");
var dbAt = rest.IndexOf("--db");
if (dbAt >= 0 && dbAt + 1 < rest.Count)
{
    connection = rest[dbAt + 1];
    rest.RemoveRange(dbAt, 2);
}
if (rest.Count == 0 || connection is null)
    return Usage();

await using var db = new Database(connection);
var store = new ServerStore(db, new CentralOptions());
var cancel = CancellationToken.None;
var logger = Microsoft.Extensions.Logging.Abstractions.NullLogger.Instance;

switch (rest[0])
{
case "servers":
{
    var status = rest.Count > 1 ? rest[1] : null;
    var rows = await store.ListAsync(status, cancel);
    if (rows.Count == 0)
        Console.WriteLine(status is null ? "No servers." : $"No {status} servers.");
    foreach (var s in rows)
        Console.WriteLine($"{s.Id,5}  {s.Status,-9} {(s.Official ? "official " : "")}{s.Name}  {s.Host}:{s.Port}" +
                          $"{(s.VerifiedAddress is null ? "" : $" (proved at {s.VerifiedAddress})")}  " +
                          $"owner {(s.OwnerAccountId?.ToString() ?? "none")}  key {Convert.ToHexStringLower(s.PublicKey)}" +
                          $"  applied {s.CreatedAt:yyyy-MM-dd}" +
                          $"{(s.HeartbeatAt is { } at ? $"  last heard {at:yyyy-MM-dd HH:mm}" : "")}");
    return 0;
}
case "approve" or "refuse" or "revoke" when rest.Count == 2 && long.TryParse(rest[1], out var id):
{
    var status = rest[0] switch
    {
        "approve" => ServerStore.Status.Approved,
        "refuse" => ServerStore.Status.Refused,
        _ => ServerStore.Status.Revoked,
    };
    if (!await store.DecideAsync(id, status, cancel))
    {
        Console.Error.WriteLine(rest[0] == "approve"
                                    ? $"Server {id} isn't a claimed application (or a revoked server) to approve."
                                    : $"No server {id}, or it is already {status}.");
        return 1;
    }
    Console.WriteLine($"Server {id} is now {status}.");
    if (status is ServerStore.Status.Revoked or ServerStore.Status.Approved)
    {
        var seasons = await ResultStore.RecalculateServerAsync(db.Source, logger, id, cancel);
        if (seasons.Count > 0)
            Console.WriteLine($"Ranks recalculated for {string.Join(", ", seasons)} " +
                              $"({(status == ServerStore.Status.Revoked ? "without" : "with")} its results).");
    }
    return 0;
}
case "recalculate" when rest.Count == 2 && StatsApi.IsSeasonId(rest[1]):
{
    var count = await ResultStore.RecalculateAsync(db.Source, logger, rest[1], cancel);
    Console.WriteLine($"Season {rest[1]} recalculated from {count} results.");
    return 0;
}
case "official" when rest.Count == 3 && long.TryParse(rest[1], out var id) && rest[2] is "on" or "off":
    if (!await store.SetOfficialAsync(id, rest[2] == "on", cancel))
    {
        Console.Error.WriteLine($"No server {id}.");
        return 1;
    }
    Console.WriteLine($"Server {id} is {(rest[2] == "on" ? "now" : "no longer")} official.");
    return 0;
case "rotate-ticket-key":
{
    var keyId = await TicketKeys.RotateAsync(db.Source, cancel);
    Console.WriteLine($"Ticket key {keyId} signs from now on; the old one stays published for " +
                      $"{TicketKeys.RetiredGrace.TotalMinutes} minutes. Game servers pick it up by themselves.");
    return 0;
}
default:
    return Usage();
}

static int Usage()
{
    Console.Error.WriteLine("""
        usage: tankgame-admin [--db CONNECTION] servers [unclaimed|pending|approved|refused|revoked]
               tankgame-admin [--db CONNECTION] approve|refuse|revoke SERVER_ID
               tankgame-admin [--db CONNECTION] official SERVER_ID on|off
               tankgame-admin [--db CONNECTION] rotate-ticket-key
               tankgame-admin [--db CONNECTION] recalculate SEASON   (e.g. 2026-Q4)
        The connection string comes from --db or TANKGAME_ADMIN_DB, e.g.
        "Host=127.0.0.1;Database=tankgame;Username=tankgame" (password from the PostgreSQL password file).
        """);
    return 2;
}
