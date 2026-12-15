const std = @import("std");
const c = @cImport({
    @cInclude("stdio.h");
});

fn nowMs() i64 {
    var t: std.os.linux.timespec = undefined;
    if (std.os.linux.clock_gettime(.REALTIME, &t) != 0) @panic("clock_gettime");
    return t.sec * 1000 + @divTrunc(t.nsec, 1_000_000);
}

fn sieve(prime: []u8) usize {
    @memset(prime, 1);
    var p: usize = 2;
    while (p * p < prime.len) : (p += 1) {
        if (prime[p] == 0) continue;
        var j = p * p;
        while (j < prime.len) : (j += p) prime[j] = 0;
    }
    var count: usize = 0;
    for (prime[2..]) |flag| count += flag;
    return count;
}

pub fn main() !void {
    const start = nowMs();
    const prime = try std.heap.c_allocator.alloc(u8, 20_000_000);
    defer std.heap.c_allocator.free(prime);
    const count = sieve(prime);
    const elapsed = nowMs() - start;
    _ = c.printf("%zu %lld\n", count, @as(c_longlong, elapsed));
}
