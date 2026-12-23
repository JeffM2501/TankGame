using System.Diagnostics;
using Npgsql;
using Xunit;

namespace TankGame.Central.Tests;

// The ticket-signing key cache under a database that stops answering: a
// key reload that never returns must not stall every /join and
// /tickets/keys behind it (as it once did, until the service restarted).
// They lock ticket_keys, which the other tests use, so they run on their own.
[CollectionDefinition(nameof(TicketKeysTests), DisableParallelization = true)]
public sealed class TicketKeysCollection;

[Collection(nameof(TicketKeysTests))]
public sealed class TicketKeysTests(CentralFixture fixture)
{
    private static readonly byte[] ServerKey = new byte[32];
    private static readonly byte[] ClientKey = new byte[32];

    // Holds ticket_keys locked, so any query on it waits, until disposed.
    private sealed class TableLock : IAsyncDisposable
    {
        private readonly NpgsqlConnection _connection;
        private readonly NpgsqlTransaction _tx;

        private TableLock(NpgsqlConnection connection, NpgsqlTransaction tx)
        {
            _connection = connection;
            _tx = tx;
        }

        public static async Task<TableLock> TakeAsync(string connectionString)
        {
            var connection = new NpgsqlConnection(connectionString);
            await connection.OpenAsync();
            var tx = await connection.BeginTransactionAsync();
            await using var cmd = new NpgsqlCommand("LOCK TABLE ticket_keys IN ACCESS EXCLUSIVE MODE", connection, tx);
            await cmd.ExecuteNonQueryAsync();
            return new TableLock(connection, tx);
        }

        public async ValueTask DisposeAsync()
        {
            await _tx.RollbackAsync();
            await _connection.DisposeAsync();
        }
    }

    private TicketKeys NewKeys(int reloadSeconds = 1) =>
        new(fixture.Db, new CentralOptions { TicketKeyReloadSeconds = reloadSeconds })
        {
            LoadTimeout = TimeSpan.FromSeconds(3),
            StaleWait = TimeSpan.FromMilliseconds(300),
        };

    [Fact]
    public async Task A_stuck_reload_does_not_stall_other_callers()
    {
        var keys = NewKeys();
        var first = TicketFormat.Parse(await keys.IssueAsync(1, "a", ServerKey, ClientKey, CancellationToken.None))!;
        await Task.Delay(TimeSpan.FromSeconds(1.2)); // the cached key is due a reload

        Task<byte[]> stuck;
        await using (await TableLock.TakeAsync(fixture.ConnectionString))
        {
            // This caller's reload waits on the lock (as a query on a poisoned
            // connection would), and it never gives up on its own.
            stuck = keys.IssueAsync(1, "a", ServerKey, ClientKey, CancellationToken.None);
            await Task.Delay(200);

            // Everyone else still gets tickets and the published keys, from the
            // key already loaded, without waiting for the reload.
            var clock = Stopwatch.StartNew();
            for (var i = 0; i < 5; ++i)
            {
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(2));
                var ticket = TicketFormat.Parse(await keys.IssueAsync(2, "b", ServerKey, ClientKey, timeout.Token))!;
                Assert.Equal(first.KeyId, ticket.KeyId);
                var published = await keys.PublishedAsync(timeout.Token);
                Assert.Contains(published, k => k.Id == first.KeyId);
            }
            Assert.True(clock.Elapsed < TimeSpan.FromSeconds(3), $"callers waited {clock.Elapsed}");
        }
        // The stuck one finishes once the database answers again.
        Assert.Equal(first.KeyId, TicketFormat.Parse(await stuck.WaitAsync(TimeSpan.FromSeconds(10)))!.KeyId);
    }

    [Fact]
    public async Task A_reload_that_never_returns_gives_up_and_the_next_call_retries()
    {
        var keys = NewKeys();
        await using (await TableLock.TakeAsync(fixture.ConnectionString))
        {
            // Nothing cached: callers wait, but only as long as they choose to...
            using var impatient = new CancellationTokenSource(TimeSpan.FromMilliseconds(500));
            var clock = Stopwatch.StartNew();
            await Assert.ThrowsAnyAsync<OperationCanceledException>(
                () => keys.IssueAsync(1, "a", ServerKey, ClientKey, impatient.Token));
            Assert.True(clock.Elapsed < TimeSpan.FromSeconds(2), $"cancelled caller waited {clock.Elapsed}");

            // ...and the load itself is bounded, even for a caller that never cancels.
            clock.Restart();
            await Assert.ThrowsAnyAsync<Exception>(
                () => keys.IssueAsync(1, "a", ServerKey, ClientKey, CancellationToken.None)
                          .WaitAsync(TimeSpan.FromSeconds(10)));
            Assert.True(clock.Elapsed < TimeSpan.FromSeconds(6), $"load gave up after {clock.Elapsed}");
        }
        // The database is back: the next call loads the key.
        Assert.NotNull(TicketFormat.Parse(await keys.IssueAsync(1, "a", ServerKey, ClientKey, CancellationToken.None)
                                              .WaitAsync(TimeSpan.FromSeconds(10))));
    }

    [Fact]
    public async Task One_callers_cancellation_does_not_fail_the_load_for_others()
    {
        var keys = NewKeys();
        Task<byte[]> patient;
        await using (await TableLock.TakeAsync(fixture.ConnectionString))
        {
            using var impatient = new CancellationTokenSource();
            var first = keys.IssueAsync(1, "a", ServerKey, ClientKey, impatient.Token);
            patient = keys.IssueAsync(2, "b", ServerKey, ClientKey, CancellationToken.None);
            await Task.Delay(200);
            impatient.Cancel();
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() => first);
            await Task.Delay(200);
        }
        Assert.NotNull(TicketFormat.Parse(await patient.WaitAsync(TimeSpan.FromSeconds(10))));
    }
}
