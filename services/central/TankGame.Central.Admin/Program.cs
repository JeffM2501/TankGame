using TankGame.Central;

// The central service's admin tool. It talks straight to the database, so it
// runs where the database can be reached (the service's own host, or through
// an SSH tunnel) and there are no admin endpoints on the internet at all.
//
//   tankgame-admin [--db CONNECTION] servers [unclaimed|pending|approved|refused|revoked]
//   tankgame-admin [--db CONNECTION] approve|refuse|revoke SERVER_ID
//   tankgame-admin [--db CONNECTION] official SERVER_ID on|off
//   tankgame-admin [--db CONNECTION] recalculate SEASON
//   tankgame-admin [--db CONNECTION] rotate-ticket-key [--now]   (--now: the old key leaked)
//   tankgame-admin [--db CONNECTION] admins
//   tankgame-admin [--db CONNECTION] add-admin NAME     (prints a link for adding a passkey)
//   tankgame-admin [--db CONNECTION] enrol NAME         (a new link: another passkey, or a lost one)
//   tankgame-admin [--db CONNECTION] disable-admin|enable-admin NAME
//
// Moderation (reports, mutes and bans) is on the admin page, behind a
// passkey (docs/CENTRAL_SERVICES.md); this tool adds the admins. Everything
// it changes goes in the audit log as "cli:USER".
//
// Revoking a server (or approving it again) recalculates the ranks of every
// season it has results in.
//
// The connection string comes from --db or TANKGAME_ADMIN_DB (passwords from
// the PostgreSQL password file, not the command line). Links to the admin
// page use TANKGAME_ADMIN_ORIGIN (default http://localhost:5081).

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
var actor = "cli:" + Environment.UserName;
var origin = (Environment.GetEnvironmentVariable("TANKGAME_ADMIN_ORIGIN") is { Length: > 0 } o
                  ? o : "http://localhost:5081").TrimEnd('/');
Task Audit(string action, string target, object? detail = null) =>
    AuditLog.WriteAsync(db.Source, null, actor, action, target, detail, cancel);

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
    List<string> seasons = [];
    if (status is ServerStore.Status.Revoked or ServerStore.Status.Approved)
    {
        seasons = await ResultStore.RecalculateServerAsync(db.Source, logger, id, cancel);
        if (seasons.Count > 0)
            Console.WriteLine($"Ranks recalculated for {string.Join(", ", seasons)} " +
                              $"({(status == ServerStore.Status.Revoked ? "without" : "with")} its results).");
    }
    await Audit("server_" + rest[0], $"server:{id}", seasons.Count == 0 ? null : new { recalculated = seasons });
    return 0;
}
case "recalculate" when rest.Count == 2 && StatsApi.IsSeasonId(rest[1]):
{
    var count = await ResultStore.RecalculateAsync(db.Source, logger, rest[1], cancel);
    Console.WriteLine($"Season {rest[1]} recalculated from {count} results.");
    await Audit("recalculate", $"season:{rest[1]}", new { results = count });
    return 0;
}
case "official" when rest.Count == 3 && long.TryParse(rest[1], out var id) && rest[2] is "on" or "off":
    if (!await store.SetOfficialAsync(id, rest[2] == "on", cancel))
    {
        Console.Error.WriteLine($"No server {id}.");
        return 1;
    }
    Console.WriteLine($"Server {id} is {(rest[2] == "on" ? "now" : "no longer")} official.");
    await Audit(rest[2] == "on" ? "server_official" : "server_unofficial", $"server:{id}");
    return 0;
case "rotate-ticket-key" when rest.Count == 1 || (rest.Count == 2 && rest[1] == "--now"):
{
    var now = rest.Count == 2;
    var keyId = await TicketKeys.RotateAsync(db.Source, cancel, immediately: now);
    Console.WriteLine(now
        ? $"Ticket key {keyId} signs from now on; the old ones are no longer published. Game servers drop them " +
          "at their next key fetch (within 5 minutes); players with old tickets just join again."
        : $"Ticket key {keyId} signs from now on; the old one stays published for " +
          $"{TicketKeys.RetiredGrace.TotalMinutes} minutes. Game servers pick it up by themselves.");
    await Audit(now ? "rotate_ticket_key_now" : "rotate_ticket_key", $"ticket_key:{keyId}");
    return 0;
}
case "admins":
{
    var admins = await AdminStore.ListAsync(db.Source, cancel);
    if (admins.Count == 0)
        Console.WriteLine("No admins. Add one with: add-admin NAME");
    foreach (var (a, disabled, passkeys) in admins)
        Console.WriteLine($"{a.Name,-24} {passkeys} passkey{(passkeys == 1 ? "" : "s")}{(disabled ? "  (disabled)" : "")}");
    return 0;
}
case "add-admin" or "enrol" when rest.Count == 2:
{
    if (rest[0] == "add-admin" && await AdminStore.AddAsync(db.Source, rest[1], actor, cancel) is null)
    {
        Console.Error.WriteLine(AdminStore.IsName(rest[1])
                                    ? $"There is already an admin called {rest[1]}."
                                    : "Admin names are 2-32 of a-z, 0-9, _ and -.");
        return 1;
    }
    var code = await AdminStore.EnrolmentAsync(db.Source, rest[1], actor, cancel);
    if (code is null)
    {
        Console.Error.WriteLine($"No admin {rest[1]}, or it is disabled.");
        return 1;
    }
    Console.WriteLine($"Open this on the admin's own computer within {AdminStore.EnrolmentLife.TotalMinutes} " +
                      "minutes to add a passkey (it works once; send it privately):");
    Console.WriteLine($"  {origin}/admin#enrol={code}");
    return 0;
}
case "disable-admin" or "enable-admin" when rest.Count == 2:
{
    var disable = rest[0] == "disable-admin";
    if (!await AdminStore.SetDisabledAsync(db.Source, rest[1], disable, actor, cancel))
    {
        Console.Error.WriteLine($"No admin {rest[1]}.");
        return 1;
    }
    Console.WriteLine(disable ? $"{rest[1]} is disabled: signed out, and its passkeys no longer work."
                              : $"{rest[1]} is enabled again.");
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
               tankgame-admin [--db CONNECTION] rotate-ticket-key [--now]
               tankgame-admin [--db CONNECTION] recalculate SEASON   (e.g. 2026-Q4)
               tankgame-admin [--db CONNECTION] admins
               tankgame-admin [--db CONNECTION] add-admin NAME | enrol NAME
               tankgame-admin [--db CONNECTION] disable-admin NAME | enable-admin NAME
        The connection string comes from --db or TANKGAME_ADMIN_DB, e.g.
        "Host=127.0.0.1;Database=tankgame;Username=tankgame" (password from the PostgreSQL password file).
        """);
    return 2;
}
