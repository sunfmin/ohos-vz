const std = @import("std");

pub const Status = enum {
    idle,
    running,
    paused,
    completed,

    pub fn toString(self: Status) []const u8 {
        return switch (self) {
            .idle => "idle",
            .running => "running",
            .paused => "paused",
            .completed => "completed",
        };
    }

    pub fn fromString(s: []const u8) ?Status {
        if (std.mem.eql(u8, s, "idle")) return .idle;
        if (std.mem.eql(u8, s, "running")) return .running;
        if (std.mem.eql(u8, s, "paused")) return .paused;
        if (std.mem.eql(u8, s, "completed")) return .completed;
        return null;
    }
};

pub const Theme = enum {
    light,
    dark,

    pub fn toString(self: Theme) []const u8 {
        return switch (self) {
            .light => "light",
            .dark => "dark",
        };
    }

    pub fn fromString(s: []const u8) ?Theme {
        if (std.mem.eql(u8, s, "light")) return .light;
        if (std.mem.eql(u8, s, "dark")) return .dark;
        return null;
    }
};

pub const PRESET_MINUTES = [_]u32{ 25, 15, 5 };

pub const TimerState = struct {
    preset_sec: u32 = 25 * 60,
    remaining_ms: u64 = 25 * 60 * 1000,
    status: Status = .idle,
    anchor_ms: i64 = 0,
    completed_sessions: u32 = 0,
    theme: Theme = .light,
    note_buf: [128]u8 = [_]u8{0} ** 128,
    note_len: usize = 0,

    pub fn note(self: *const TimerState) []const u8 {
        return self.note_buf[0..self.note_len];
    }

    pub fn setNote(self: *TimerState, text: []const u8) void {
        const n = @min(text.len, self.note_buf.len);
        @memcpy(self.note_buf[0..n], text[0..n]);
        self.note_len = n;
    }

    pub fn totalMs(self: *const TimerState) u64 {
        return @as(u64, self.preset_sec) * 1000;
    }

    pub fn effectiveRemainingMs(self: *const TimerState, now_ms: i64) u64 {
        if (self.status != .running) return self.remaining_ms;
        if (now_ms <= self.anchor_ms) return self.remaining_ms;
        const elapsed: u64 = @intCast(now_ms - self.anchor_ms);
        if (elapsed >= self.remaining_ms) return 0;
        return self.remaining_ms - elapsed;
    }

    /// Advances running state to `now_ms`. Returns true if completion occurred.
    pub fn tick(self: *TimerState, now_ms: i64) bool {
        if (self.status != .running) return false;
        const rem = self.effectiveRemainingMs(now_ms);
        if (rem == 0) {
            self.remaining_ms = 0;
            self.status = .completed;
            self.anchor_ms = now_ms;
            self.completed_sessions += 1;
            return true;
        }
        return false;
    }

    pub fn start(self: *TimerState, now_ms: i64) void {
        if (self.status == .running) return;
        if (self.status == .completed or self.remaining_ms == 0) {
            self.remaining_ms = self.totalMs();
        }
        self.status = .running;
        self.anchor_ms = now_ms;
    }

    pub fn pause(self: *TimerState, now_ms: i64) void {
        if (self.status != .running) return;
        const rem = self.effectiveRemainingMs(now_ms);
        self.remaining_ms = rem;
        self.anchor_ms = now_ms;
        if (rem == 0) {
            self.status = .completed;
            self.completed_sessions += 1;
        } else {
            self.status = .paused;
        }
    }

    pub fn resumeTimer(self: *TimerState, now_ms: i64) void {
        if (self.status != .paused) return;
        if (self.remaining_ms == 0) {
            self.remaining_ms = self.totalMs();
        }
        self.status = .running;
        self.anchor_ms = now_ms;
    }

    pub fn toggleRun(self: *TimerState, now_ms: i64) void {
        switch (self.status) {
            .idle, .completed => self.start(now_ms),
            .running => self.pause(now_ms),
            .paused => self.resumeTimer(now_ms),
        }
    }

    pub fn reset(self: *TimerState, now_ms: i64) void {
        self.remaining_ms = self.totalMs();
        self.status = .idle;
        self.anchor_ms = now_ms;
    }

    pub fn selectPreset(self: *TimerState, minutes: u32, now_ms: i64) void {
        if (minutes == 0 or minutes > 180) return;
        self.preset_sec = minutes * 60;
        self.remaining_ms = self.totalMs();
        self.status = .idle;
        self.anchor_ms = now_ms;
    }

    pub fn toggleTheme(self: *TimerState) void {
        self.theme = if (self.theme == .light) .dark else .light;
    }

    pub fn progressFraction(self: *const TimerState, now_ms: i64) f32 {
        const total = self.totalMs();
        if (total == 0) return 0;
        const rem = self.effectiveRemainingMs(now_ms);
        const done = total - @min(total, rem);
        return @as(f32, @floatFromInt(done)) / @as(f32, @floatFromInt(total));
    }

    pub fn formatClock(self: *const TimerState, now_ms: i64, out: *[5]u8) void {
        const rem_ms = self.effectiveRemainingMs(now_ms);
        const total_sec: u32 = @intCast((rem_ms + 999) / 1000);
        const mins: u32 = @min(99, total_sec / 60);
        const secs: u32 = total_sec % 60;
        out[0] = @intCast('0' + (mins / 10));
        out[1] = @intCast('0' + (mins % 10));
        out[2] = ':';
        out[3] = @intCast('0' + (secs / 10));
        out[4] = @intCast('0' + (secs % 10));
    }

    pub fn serializeJson(self: *const TimerState, buf: []u8) ![]const u8 {
        var escaped_note: [256]u8 = undefined;
        var e_len: usize = 0;
        for (self.note()) |ch| {
            if (ch == '"' or ch == '\\') {
                if (e_len + 2 > escaped_note.len) break;
                escaped_note[e_len] = '\\';
                escaped_note[e_len + 1] = ch;
                e_len += 2;
            } else if (ch >= 0x20 and ch < 0x7f) {
                if (e_len + 1 > escaped_note.len) break;
                escaped_note[e_len] = ch;
                e_len += 1;
            }
        }
        return std.fmt.bufPrint(
            buf,
            "{{\n" ++
                "  \"schema\": 1,\n" ++
                "  \"preset_sec\": {d},\n" ++
                "  \"remaining_ms\": {d},\n" ++
                "  \"status\": \"{s}\",\n" ++
                "  \"anchor_ms\": {d},\n" ++
                "  \"completed_sessions\": {d},\n" ++
                "  \"theme\": \"{s}\",\n" ++
                "  \"note\": \"{s}\"\n" ++
                "}}\n",
            .{
                self.preset_sec,
                self.remaining_ms,
                self.status.toString(),
                self.anchor_ms,
                self.completed_sessions,
                self.theme.toString(),
                escaped_note[0..e_len],
            },
        );
    }

    pub fn parseJson(text: []const u8) !TimerState {
        var state = TimerState{};
        if (findJsonUint(text, "\"preset_sec\"")) |v| {
            if (v >= 60 and v <= 180 * 60) state.preset_sec = @intCast(v);
        }
        if (findJsonUint(text, "\"remaining_ms\"")) |v| {
            state.remaining_ms = v;
        }
        if (findJsonInt(text, "\"anchor_ms\"")) |v| {
            state.anchor_ms = v;
        }
        if (findJsonUint(text, "\"completed_sessions\"")) |v| {
            state.completed_sessions = @intCast(@min(v, 999999));
        }
        if (findJsonString(text, "\"status\"")) |s| {
            if (Status.fromString(s)) |st| state.status = st;
        }
        if (findJsonString(text, "\"theme\"")) |s| {
            if (Theme.fromString(s)) |th| state.theme = th;
        }
        if (findJsonString(text, "\"note\"")) |s| {
            state.setNote(s);
        }
        if (state.remaining_ms > state.totalMs() and state.status == .idle) {
            state.remaining_ms = state.totalMs();
        }
        return state;
    }

    pub fn loadFile(io: std.Io, path: []const u8) TimerState {
        var buf: [4096]u8 = undefined;
        const data = std.Io.Dir.cwd().readFile(io, path, &buf) catch return TimerState{};
        return parseJson(data) catch TimerState{};
    }

    pub fn saveFileAtomic(self: *const TimerState, io: std.Io, path: []const u8) !void {
        var json_buf: [2048]u8 = undefined;
        const payload = try self.serializeJson(&json_buf);
        var tmp_buf: [512]u8 = undefined;
        const tmp_path = try std.fmt.bufPrint(&tmp_buf, "{s}.tmp", .{path});
        try std.Io.Dir.cwd().writeFile(io, .{ .sub_path = tmp_path, .data = payload });
        try std.Io.Dir.cwd().rename(tmp_path, std.Io.Dir.cwd(), path, io);
    }
};

fn findJsonValueStart(text: []const u8, key: []const u8) ?usize {
    const pos = std.mem.indexOf(u8, text, key) orelse return null;
    var i = pos + key.len;
    while (i < text.len and (text[i] == ' ' or text[i] == '\t' or text[i] == ':')) : (i += 1) {}
    if (i >= text.len) return null;
    return i;
}

fn findJsonUint(text: []const u8, key: []const u8) ?u64 {
    const start = findJsonValueStart(text, key) orelse return null;
    var end = start;
    while (end < text.len and text[end] >= '0' and text[end] <= '9') : (end += 1) {}
    if (end == start) return null;
    return std.fmt.parseInt(u64, text[start..end], 10) catch null;
}

fn findJsonInt(text: []const u8, key: []const u8) ?i64 {
    const start = findJsonValueStart(text, key) orelse return null;
    var end = start;
    if (end < text.len and text[end] == '-') end += 1;
    const digits_start = end;
    while (end < text.len and text[end] >= '0' and text[end] <= '9') : (end += 1) {}
    if (end == digits_start) return null;
    return std.fmt.parseInt(i64, text[start..end], 10) catch null;
}

fn findJsonString(text: []const u8, key: []const u8) ?[]const u8 {
    const start = findJsonValueStart(text, key) orelse return null;
    if (text[start] != '"') return null;
    const s = start + 1;
    var i = s;
    while (i < text.len and text[i] != '"') : (i += 1) {
        if (text[i] == '\\' and i + 1 < text.len) i += 1;
    }
    if (i >= text.len) return null;
    return text[s..i];
}

test "timer start pause resume and complete lifecycle" {
    var st = TimerState{};
    st.selectPreset(5, 1000);
    try std.testing.expectEqual(@as(u64, 300_000), st.effectiveRemainingMs(1000));

    st.start(1000);
    try std.testing.expectEqual(Status.running, st.status);
    try std.testing.expectEqual(@as(u64, 290_000), st.effectiveRemainingMs(11_000));

    st.pause(11_000);
    try std.testing.expectEqual(Status.paused, st.status);
    try std.testing.expectEqual(@as(u64, 290_000), st.effectiveRemainingMs(50_000));

    st.resumeTimer(50_000);
    try std.testing.expectEqual(Status.running, st.status);
    try std.testing.expectEqual(@as(u64, 285_000), st.effectiveRemainingMs(55_000));

    try std.testing.expect(st.tick(350_000));
    try std.testing.expectEqual(Status.completed, st.status);
    try std.testing.expectEqual(@as(u32, 1), st.completed_sessions);

    var clock: [5]u8 = undefined;
    st.formatClock(350_000, &clock);
    try std.testing.expectEqualStrings("00:00", &clock);
}

test "timer state survives serialization across candidate switch while running" {
    var st = TimerState{};
    st.completed_sessions = 3;
    st.theme = .dark;
    st.setNote("Deep work sprint");
    st.start(1_700_000_000_000);

    var buf: [2048]u8 = undefined;
    const encoded = try st.serializeJson(&buf);
    const reloaded = try TimerState.parseJson(encoded);

    try std.testing.expectEqual(Status.running, reloaded.status);
    try std.testing.expectEqual(Theme.dark, reloaded.theme);
    try std.testing.expectEqual(@as(u32, 3), reloaded.completed_sessions);
    try std.testing.expectEqualStrings("Deep work sprint", reloaded.note());
    // 12.5 seconds after start, reloaded process shows exact remaining countdown.
    try std.testing.expectEqual(
        @as(u64, 25 * 60 * 1000 - 12_500),
        reloaded.effectiveRemainingMs(1_700_000_012_500),
    );
}
