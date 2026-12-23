namespace TankGame.Central;

// Season stats and leaderboards (Phase 9 milestone 6). The leaderboard and
// the season list are public; your own stats need a bearer token.
public static class StatsApi
{
    public sealed record SeasonList(string Current, long CurrentEnds, List<string> Seasons);
    public sealed record StatsResponse(string Season, int Rating, int Peak, string Tier, long? Place, int Matches,
                                       int Wins, int Losses, int Draws, int Kills, int Deaths, int Captures, long Score,
                                       int Minutes, int PlacementLeft);
    public sealed record LeaderRow(long Place, long AccountId, string Name, int Rating, string Tier, int Matches,
                                   int Wins);
    public sealed record Leaderboard(string Season, long Total, List<LeaderRow> Entries);

    public const int MaxLeaderboard = 100;

    public static string TierName(Ranking.Tier tier) => tier.ToString().ToLowerInvariant();

    // "2026-Q4", a real quarter.
    public static bool IsSeasonId(string? text) =>
        text is { Length: 7 } && text[4] == '-' && text[5] == 'Q' && text[6] is >= '1' and <= '4' &&
        int.TryParse(text.AsSpan(0, 4), out var year) && year is >= 2000 and <= 9999;

    private static IResult BadSeason() => Results.Json(new SignIn.ErrorResponse("bad_season"), statusCode: 400);

    public static void Map(WebApplication app)
    {
        var stats = app.MapGroup("/stats").RequireRateLimiting("stats");

        stats.MapGet("/seasons", async (ResultStore results, CancellationToken cancel) =>
        {
            var current = Season.Current();
            return Results.Json(new SeasonList(current.Id, current.Ends.ToUnixTimeSeconds(),
                                               await results.SeasonsAsync(cancel)));
        });

        stats.MapGet("/leaderboard", async (string? season, int? offset, int? limit, ResultStore results,
                                            CancellationToken cancel) =>
        {
            season ??= Season.Current().Id;
            if (!IsSeasonId(season))
                return BadSeason();
            var (total, entries) = await results.LeaderboardAsync(season, Math.Clamp(offset ?? 0, 0, 1_000_000),
                                                                  Math.Clamp(limit ?? MaxLeaderboard, 1, MaxLeaderboard),
                                                                  cancel);
            return Results.Json(new Leaderboard(season, total,
                                                entries.Select(e => new LeaderRow(e.Place, e.AccountId, e.Name,
                                                                                  (int)Math.Round(e.Rating),
                                                                                  TierName(e.Tier), e.Matches,
                                                                                  e.Wins)).ToList()));
        });

        stats.MapGet("/me", async (HttpContext http, string? season, AccountStore accounts, ResultStore results,
                                   CancellationToken cancel) =>
        {
            var account = await AccountApi.BearerAsync(http, accounts, cancel);
            if (account is null)
                return AccountApi.Unauthorized();
            season ??= Season.Current().Id;
            if (!IsSeasonId(season))
                return BadSeason();
            var s = await results.StatsAsync(account.Id, season, cancel);
            return Results.Json(new StatsResponse(s.Season, (int)Math.Round(s.Rating), (int)Math.Round(s.Peak),
                                                  TierName(s.Tier), s.Place, s.Matches, s.Wins, s.Losses, s.Draws,
                                                  s.Kills, s.Deaths, s.Captures, s.Score, (int)(s.Seconds / 60),
                                                  s.PlacementLeft));
        });
    }
}
