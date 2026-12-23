namespace TankGame.Central;

// Season ratings (Phase 9 milestone 6): pairwise Elo. Each rated player is
// compared with every rated opponent (in team modes, every rated player on
// another team): a win against them scores 1, a draw a half, a loss 0, and
// the rating moves by K times the average of (score - expected). Free-for-all
// compares players' scores; team modes compare their teams' scores.
public static class Ranking
{
    public const double Start = 1000;
    public const double K = 32;
    // The per-server limit (fixed, so the admin tool's recalculation agrees
    // with the service): rating gained through one server in a season counts
    // in full up to ServerGainFull, and at ServerGainRest past it.
    public const double ServerGainFull = 200;
    public const double ServerGainRest = 0.25;

    // Rank tiers, from the rating once the placement matches are played.
    public enum Tier { Unranked = 0, Bronze = 1, Silver = 2, Gold = 3, Platinum = 4, Diamond = 5 }

    public static Tier TierOf(double rating, int matches, int placementMatches) => matches < placementMatches
        ? Tier.Unranked
        : rating switch
        {
            < 950 => Tier.Bronze,
            < 1100 => Tier.Silver,
            < 1250 => Tier.Gold,
            < 1400 => Tier.Platinum,
            _ => Tier.Diamond,
        };

    public sealed record Entry(int Team, int Score, double Rating);

    // How each player did against the others: win, loss or draw.
    public static string[] Outcomes(IReadOnlyList<Entry> players, bool teams, IReadOnlyList<int> teamScores)
    {
        var mine = (Entry p) => teams ? teamScores[p.Team] : p.Score;
        var outcomes = new string[players.Count];
        for (var i = 0; i < players.Count; ++i)
        {
            var me = mine(players[i]);
            // The best of everyone else (other teams, in team modes).
            int? best = null;
            if (teams)
            {
                for (var t = 0; t < teamScores.Count; ++t)
                    if (t != players[i].Team)
                        best = best is null ? teamScores[t] : Math.Max(best.Value, teamScores[t]);
            }
            else
            {
                for (var j = 0; j < players.Count; ++j)
                    if (j != i)
                        best = best is null ? players[j].Score : Math.Max(best.Value, players[j].Score);
            }
            outcomes[i] = best is null || me > best ? "win" : me == best ? "draw" : "loss";
        }
        return outcomes;
    }

    // The rating change for each player, before the per-server limit.
    public static double[] Changes(IReadOnlyList<Entry> players, bool teams, IReadOnlyList<int> teamScores)
    {
        var changes = new double[players.Count];
        for (var i = 0; i < players.Count; ++i)
        {
            double sum = 0;
            var opponents = 0;
            for (var j = 0; j < players.Count; ++j)
            {
                if (i == j || (teams && players[i].Team == players[j].Team))
                    continue;
                var (a, b) = teams ? (teamScores[players[i].Team], teamScores[players[j].Team])
                                   : (players[i].Score, players[j].Score);
                var actual = a > b ? 1.0 : a == b ? 0.5 : 0.0;
                var expected = 1.0 / (1.0 + Math.Pow(10, (players[j].Rating - players[i].Rating) / 400.0));
                sum += actual - expected;
                ++opponents;
            }
            changes[i] = opponents == 0 ? 0 : K * sum / opponents;
        }
        return changes;
    }

    // The per-server limit: a gain counts in full while the player's gains
    // through this server this season are under `full`, and at `rest` (a
    // fraction) past it. Losses always count. Returns what counts, and the
    // new total gained through the server.
    public static (double Counted, double Gained) Limit(double change, double gainedBefore, double full, double rest)
    {
        if (change <= 0)
            return (change, gainedBefore);
        var inFull = Math.Clamp(full - gainedBefore, 0, change);
        return (inFull + (change - inFull) * rest, gainedBefore + change);
    }
}
