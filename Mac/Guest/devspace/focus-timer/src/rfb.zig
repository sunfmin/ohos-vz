const std = @import("std");
const builtin = @import("builtin");
const canvas_mod = @import("canvas.zig");
const timer_mod = @import("timer.zig");
const ui_mod = @import("ui.zig");

const Canvas = canvas_mod.Canvas;
const TimerState = timer_mod.TimerState;
const Layout = ui_mod.Layout;

var g_stop_requested = std.atomic.Value(bool).init(false);

fn handleSignal(_: std.posix.SIG) callconv(.c) void {
    g_stop_requested.store(true, .release);
}

pub fn installSignalHandlers() void {
    const act = std.posix.Sigaction{
        .handler = .{ .handler = handleSignal },
        .mask = std.posix.sigemptyset(),
        .flags = 0,
    };
    std.posix.sigaction(.TERM, &act, null);
    std.posix.sigaction(.INT, &act, null);
    const ign = std.posix.Sigaction{
        .handler = .{ .handler = std.posix.SIG.IGN },
        .mask = std.posix.sigemptyset(),
        .flags = 0,
    };
    std.posix.sigaction(.PIPE, &ign, null);
}

pub const ServerConfig = struct {
    socket_path: []const u8,
    state_path: ?[]const u8 = null,
    controls_path: ?[]const u8 = null,
    action_req_path: ?[]const u8 = null,
    build_error_file: ?[]const u8 = null,
    build_error_inline: ?[]const u8 = null,
    release_id: []const u8 = "dev-local",
    trial_id: ?[]const u8 = null,
    trial_nonce: ?[]const u8 = null,
    initial_width: u32 = 540,
    initial_height: u32 = 960,
};

fn readExactFd(fd: std.posix.fd_t, buf: []u8) !void {
    var got: usize = 0;
    while (got < buf.len) {
        const n = std.posix.read(fd, buf[got..]) catch |err| switch (err) {
            error.WouldBlock => {
                var pfds = [_]std.posix.pollfd{.{ .fd = fd, .events = std.posix.POLL.IN, .revents = 0 }};
                const ready = std.posix.poll(&pfds, 500) catch return error.ConnectionClosed;
                if (ready == 0) continue;
                continue;
            },
            else => return error.ConnectionClosed,
        };
        if (n == 0) return error.ConnectionClosed;
        got += n;
    }
}

fn writeAllFd(fd: std.posix.fd_t, data: []const u8) !void {
    var sent: usize = 0;
    while (sent < data.len) {
        const chunk = data[sent..];
        if (builtin.os.tag == .linux) {
            const rc = std.os.linux.write(fd, chunk.ptr, chunk.len);
            switch (std.posix.errno(rc)) {
                .SUCCESS => {
                    if (rc == 0) return error.ConnectionClosed;
                    sent += rc;
                },
                .INTR => continue,
                .AGAIN => {
                    var pfds = [_]std.posix.pollfd{.{ .fd = fd, .events = std.posix.POLL.OUT, .revents = 0 }};
                    _ = std.posix.poll(&pfds, 500) catch return error.ConnectionClosed;
                },
                else => return error.ConnectionClosed,
            }
        } else {
            const rc = std.c.write(fd, chunk.ptr, chunk.len);
            if (rc < 0) {
                const e = std.posix.errno(rc);
                if (e == .INTR) continue;
                if (e == .AGAIN) {
                    var pfds = [_]std.posix.pollfd{.{ .fd = fd, .events = std.posix.POLL.OUT, .revents = 0 }};
                    _ = std.posix.poll(&pfds, 500) catch return error.ConnectionClosed;
                    continue;
                }
                return error.ConnectionClosed;
            }
            if (rc == 0) return error.ConnectionClosed;
            sent += @intCast(rc);
        }
    }
}

fn readBe16(b: *const [2]u8) u16 {
    return (@as(u16, b[0]) << 8) | @as(u16, b[1]);
}

fn readBe32(b: *const [4]u8) u32 {
    return (@as(u32, b[0]) << 24) | (@as(u32, b[1]) << 16) | (@as(u32, b[2]) << 8) | @as(u32, b[3]);
}

fn writeBe16(out: *[2]u8, v: u16) void {
    out[0] = @intCast((v >> 8) & 0xff);
    out[1] = @intCast(v & 0xff);
}

fn writeBe32(out: *[4]u8, v: u32) void {
    out[0] = @intCast((v >> 24) & 0xff);
    out[1] = @intCast((v >> 16) & 0xff);
    out[2] = @intCast((v >> 8) & 0xff);
    out[3] = @intCast(v & 0xff);
}

pub fn encodeExtendedDesktopSizeRect(w: u16, h: u16, client_initiated: bool) [32]u8 {
    var buf: [32]u8 = [_]u8{0} ** 32;
    // x = 1 if client requested SetDesktopSize, 0 for server-initiated announcement.
    writeBe16(buf[0..2], if (client_initiated) 1 else 0);
    writeBe16(buf[2..4], 0); // y = 0 (no error)
    writeBe16(buf[4..6], w);
    writeBe16(buf[6..8], h);
    writeBe32(buf[8..12], @bitCast(@as(i32, -308)));
    buf[12] = 1; // number of screens
    // Screen descriptor (16 bytes at offset 16..32):
    writeBe32(buf[16..20], 1); // screen id
    writeBe16(buf[20..22], 0); // x
    writeBe16(buf[22..24], 0); // y
    writeBe16(buf[24..26], w);
    writeBe16(buf[26..28], h);
    writeBe32(buf[28..32], 0); // flags
    return buf;
}

fn loadBuildError(io: std.Io, cfg: ServerConfig, buf: []u8) ?[]const u8 {
    if (cfg.build_error_inline) |msg| return msg;
    const path = cfg.build_error_file orelse return null;
    const data = std.Io.Dir.cwd().readFile(io, path, buf) catch return null;
    const trimmed = std.mem.trim(u8, data, " \t\r\n");
    if (trimmed.len == 0) return null;
    return trimmed;
}

fn persistControls(alloc: std.mem.Allocator, io: std.Io, path: ?[]const u8, layout: *const Layout, state: *const TimerState, ctx: ui_mod.RenderContext) void {
    const out_path = path orelse return;
    const json = ui_mod.writeControlsJson(alloc, layout, state, ctx) catch return;
    defer alloc.free(json);
    var tmp_buf: [512]u8 = undefined;
    const tmp = std.fmt.bufPrint(&tmp_buf, "{s}.tmp", .{out_path}) catch return;
    std.Io.Dir.cwd().writeFile(io, .{ .sub_path = tmp, .data = json }) catch return;
    std.Io.Dir.cwd().rename(tmp, std.Io.Dir.cwd(), out_path, io) catch {};
}

fn writeActionRequest(io: std.Io, cfg: ServerConfig, action: []const u8) void {
    const path = cfg.action_req_path orelse return;
    const nonce = cfg.trial_nonce orelse "none";
    var buf: [256]u8 = undefined;
    const payload = std.fmt.bufPrint(&buf, "{s} {s}\n", .{ action, nonce }) catch return;
    var tmp_buf: [512]u8 = undefined;
    const tmp = std.fmt.bufPrint(&tmp_buf, "{s}.tmp", .{path}) catch return;
    std.Io.Dir.cwd().writeFile(io, .{ .sub_path = tmp, .data = payload }) catch return;
    std.Io.Dir.cwd().rename(tmp, std.Io.Dir.cwd(), path, io) catch {};
}

fn nowMs(io: std.Io) i64 {
    return std.Io.Clock.real.now(io).toMilliseconds();
}

pub fn runServer(alloc: std.mem.Allocator, io: std.Io, state: *TimerState, cfg: ServerConfig) !void {
    installSignalHandlers();

    var width: u32 = std.math.clamp(cfg.initial_width, 360, 2048);
    var height: u32 = std.math.clamp(cfg.initial_height, 360, 2048);
    var pixels = try alloc.alloc(u32, @as(usize, width) * @as(usize, height));
    defer alloc.free(pixels);

    // Export initial controls.json BEFORE creating rfb.sock so callers waiting on
    // socket readiness always observe the new release's control geometry atomically.
    {
        var err_buf: [512]u8 = undefined;
        const berr = loadBuildError(io, cfg, &err_buf);
        const ctx = ui_mod.RenderContext{
            .release_id = cfg.release_id,
            .trial_id = cfg.trial_id,
            .build_error = berr,
            .now_ms = nowMs(io),
        };
        var canvas = Canvas{ .width = width, .height = height, .pixels = pixels };
        const lay = ui_mod.render(&canvas, state, ctx);
        persistControls(alloc, io, cfg.controls_path, &lay, state, ctx);
    }

    // Remove stale socket path if present, then bind & listen.
    std.Io.Dir.cwd().deleteFile(io, cfg.socket_path) catch {};
    const addr = try std.Io.net.UnixAddress.init(cfg.socket_path);
    var server = try addr.listen(io, .{});
    defer {
        server.deinit(io);
        std.Io.Dir.cwd().deleteFile(io, cfg.socket_path) catch {};
    }

    while (!g_stop_requested.load(.acquire)) {
        var pfds = [_]std.posix.pollfd{.{
            .fd = server.socket.handle,
            .events = std.posix.POLL.IN,
            .revents = 0,
        }};
        const nready = std.posix.poll(&pfds, 250) catch 0;
        if (g_stop_requested.load(.acquire)) break;
        if (nready == 0) {
            if (cfg.state_path) |sp| {
                var sbuf: [2048]u8 = undefined;
                if (std.Io.Dir.cwd().readFile(io, sp, &sbuf)) |sdata| {
                    if (TimerState.parseJson(sdata)) |reloaded| {
                        state.* = reloaded;
                    } else |_| {}
                } else |_| {}
            }
            if (state.tick(nowMs(io))) {
                if (cfg.state_path) |sp| state.saveFileAtomic(io, sp) catch {};
            }
            continue;
        }
        if ((pfds[0].revents & std.posix.POLL.IN) == 0) continue;

        const stream = server.accept(io) catch continue;
        defer stream.close(io);
        handleClient(alloc, io, stream.socket.handle, state, cfg, &width, &height, &pixels) catch {};
    }
}

fn handleClient(
    alloc: std.mem.Allocator,
    io: std.Io,
    fd: std.posix.fd_t,
    state: *TimerState,
    cfg: ServerConfig,
    width_ptr: *u32,
    height_ptr: *u32,
    pixels_ptr: *[]u32,
) !void {
    // RFB 3.8 handshake.
    try writeAllFd(fd, "RFB 003.008\n");
    var client_ver: [12]u8 = undefined;
    try readExactFd(fd, &client_ver);
    if (!std.mem.startsWith(u8, &client_ver, "RFB ")) return error.BadVersion;

    // Security type 1 (None).
    try writeAllFd(fd, &[_]u8{ 1, 1 });
    var chosen_sec: [1]u8 = undefined;
    try readExactFd(fd, &chosen_sec);
    if (chosen_sec[0] != 1) return error.UnsupportedSecurity;
    try writeAllFd(fd, &[_]u8{ 0, 0, 0, 0 });

    // ClientInit.
    var client_init: [1]u8 = undefined;
    try readExactFd(fd, &client_init);

    // ServerInit.
    const title = "Focus Timer";
    var init_pkt: [24 + title.len]u8 = [_]u8{0} ** (24 + title.len);
    writeBe16(init_pkt[0..2], @intCast(width_ptr.*));
    writeBe16(init_pkt[2..4], @intCast(height_ptr.*));
    init_pkt[4] = 32; // bpp
    init_pkt[5] = 24; // depth
    init_pkt[6] = 0; // little endian
    init_pkt[7] = 1; // true color
    writeBe16(init_pkt[8..10], 255); // r max
    writeBe16(init_pkt[10..12], 255); // g max
    writeBe16(init_pkt[12..14], 255); // b max
    init_pkt[14] = 0; // r shift
    init_pkt[15] = 8; // g shift
    init_pkt[16] = 16; // b shift
    writeBe32(init_pkt[20..24], title.len);
    @memcpy(init_pkt[24..], title);
    try writeAllFd(fd, &init_pkt);

    var supports_extended = false;
    var announced_extended = false;
    var pending_resize_ack = false;
    var update_requested = false;
    var dirty = true;
    var prev_button_down = false;
    var last_clock = [5]u8{ 0, 0, 0, 0, 0 };
    var last_err_len: usize = 0;
    var last_state_hash: u64 = 0;
    if (cfg.state_path) |sp| {
        var sbuf: [2048]u8 = undefined;
        if (std.Io.Dir.cwd().readFile(io, sp, &sbuf)) |sdata| {
            if (TimerState.parseJson(sdata)) |reloaded| {
                state.* = reloaded;
            } else |_| {}
            last_state_hash = std.hash.Wyhash.hash(0, sdata);
        } else |_| {}
    }
    var last_layout: Layout = undefined;
    var has_layout = false;

    while (!g_stop_requested.load(.acquire)) {
        if (cfg.state_path) |sp| {
            var sbuf: [2048]u8 = undefined;
            if (std.Io.Dir.cwd().readFile(io, sp, &sbuf)) |sdata| {
                const h = std.hash.Wyhash.hash(0, sdata);
                if (h != last_state_hash) {
                    if (TimerState.parseJson(sdata)) |reloaded| {
                        state.* = reloaded;
                        last_state_hash = h;
                        dirty = true;
                    } else |_| {}
                }
            } else |_| {}
        }
        const now = nowMs(io);
        if (state.tick(now)) {
            if (cfg.state_path) |sp| state.saveFileAtomic(io, sp) catch {};
            dirty = true;
        }
        var cur_clock: [5]u8 = undefined;
        state.formatClock(now, &cur_clock);
        if (!std.mem.eql(u8, &cur_clock, &last_clock)) {
            dirty = true;
        }

        var err_buf: [512]u8 = undefined;
        const berr = loadBuildError(io, cfg, &err_buf);
        const cur_err_len = if (berr) |e| e.len else 0;
        if (cur_err_len != last_err_len) {
            last_err_len = cur_err_len;
            dirty = true;
        }

        if (update_requested and (dirty or pending_resize_ack)) {
            const ctx = ui_mod.RenderContext{
                .release_id = cfg.release_id,
                .trial_id = cfg.trial_id,
                .build_error = berr,
                .now_ms = now,
            };
            var canvas = Canvas{
                .width = width_ptr.*,
                .height = height_ptr.*,
                .pixels = pixels_ptr.*,
            };
            last_layout = ui_mod.render(&canvas, state, ctx);
            has_layout = true;
            last_clock = cur_clock;
            persistControls(alloc, io, cfg.controls_path, &last_layout, state, ctx);

            const send_ext = supports_extended and (!announced_extended or pending_resize_ack);
            const rect_count: u16 = if (send_ext) 2 else 1;
            var hdr: [4]u8 = .{ 0, 0, 0, 0 };
            writeBe16(hdr[2..4], rect_count);
            try writeAllFd(fd, &hdr);

            if (send_ext) {
                const ext_rect = encodeExtendedDesktopSizeRect(
                    @intCast(width_ptr.*),
                    @intCast(height_ptr.*),
                    pending_resize_ack,
                );
                try writeAllFd(fd, &ext_rect);
                announced_extended = true;
                pending_resize_ack = false;
            }

            var raw_hdr: [12]u8 = [_]u8{0} ** 12;
            writeBe16(raw_hdr[0..2], 0);
            writeBe16(raw_hdr[2..4], 0);
            writeBe16(raw_hdr[4..6], @intCast(width_ptr.*));
            writeBe16(raw_hdr[6..8], @intCast(height_ptr.*));
            writeBe32(raw_hdr[8..12], 0); // Raw encoding
            try writeAllFd(fd, &raw_hdr);
            const byte_slice = std.mem.sliceAsBytes(pixels_ptr.*[0 .. @as(usize, width_ptr.*) * @as(usize, height_ptr.*)]);
            try writeAllFd(fd, byte_slice);

            update_requested = false;
            dirty = false;
        }

        var pfds = [_]std.posix.pollfd{.{
            .fd = fd,
            .events = std.posix.POLL.IN,
            .revents = 0,
        }};
        const nready = std.posix.poll(&pfds, 200) catch return;
        if (nready == 0) continue;
        if ((pfds[0].revents & (std.posix.POLL.ERR | std.posix.POLL.HUP | std.posix.POLL.NVAL)) != 0 and
            (pfds[0].revents & std.posix.POLL.IN) == 0)
        {
            return;
        }
        if ((pfds[0].revents & std.posix.POLL.IN) == 0) continue;

        var msg_type: [1]u8 = undefined;
        try readExactFd(fd, &msg_type);
        switch (msg_type[0]) {
            0 => {
                // SetPixelFormat (19 remaining bytes)
                var skip: [19]u8 = undefined;
                try readExactFd(fd, &skip);
            },
            2 => {
                // SetEncodings
                var head: [3]u8 = undefined;
                try readExactFd(fd, &head);
                const count = readBe16(head[1..3]);
                var i: u16 = 0;
                while (i < count) : (i += 1) {
                    var enc_b: [4]u8 = undefined;
                    try readExactFd(fd, &enc_b);
                    const enc: i32 = @bitCast(readBe32(&enc_b));
                    if (enc == -308) supports_extended = true;
                }
            },
            3 => {
                // FramebufferUpdateRequest (9 remaining bytes)
                var req: [9]u8 = undefined;
                try readExactFd(fd, &req);
                if (req[0] == 0) dirty = true; // non-incremental -> full frame
                update_requested = true;
            },
            4 => {
                // KeyEvent (7 remaining bytes)
                var key_b: [7]u8 = undefined;
                try readExactFd(fd, &key_b);
                const down = key_b[0] != 0;
                const sym = readBe32(key_b[3..7]);
                if (down) {
                    const action: ui_mod.Action = switch (sym) {
                        ' ' => .toggle_run,
                        'r', 'R' => .reset,
                        't', 'T' => .toggle_theme,
                        '1' => .preset_25,
                        '2' => .preset_15,
                        '3' => .preset_5,
                        'k', 'K' => if (cfg.trial_id != null) .keep_candidate else .none,
                        'u', 'U' => if (cfg.trial_id != null) .rollback_candidate else .none,
                        else => .none,
                    };
                    if (applyAction(io, state, cfg, action)) {
                        if (cfg.state_path) |sp| {
                            var sbuf: [2048]u8 = undefined;
                            if (std.Io.Dir.cwd().readFile(io, sp, &sbuf)) |sdata| {
                                last_state_hash = std.hash.Wyhash.hash(0, sdata);
                            } else |_| {}
                        }
                        dirty = true;
                    }
                }
            },
            5 => {
                // PointerEvent (5 remaining bytes)
                var ptr_b: [5]u8 = undefined;
                try readExactFd(fd, &ptr_b);
                const down = (ptr_b[0] & 1) != 0;
                const px: i32 = @intCast(readBe16(ptr_b[1..3]));
                const py: i32 = @intCast(readBe16(ptr_b[3..5]));
                if (down and !prev_button_down and has_layout) {
                    if (last_layout.hitTest(px, py)) |ctrl| {
                        if (applyAction(io, state, cfg, ctrl.action)) {
                            if (cfg.state_path) |sp| {
                                var sbuf: [2048]u8 = undefined;
                                if (std.Io.Dir.cwd().readFile(io, sp, &sbuf)) |sdata| {
                                    last_state_hash = std.hash.Wyhash.hash(0, sdata);
                                } else |_| {}
                            }
                            dirty = true;
                        }
                    }
                }
                prev_button_down = down;
            },
            6 => {
                // ClientCutText
                var cut_h: [7]u8 = undefined;
                try readExactFd(fd, &cut_h);
                var rem = readBe32(cut_h[3..7]);
                var sink: [256]u8 = undefined;
                while (rem > 0) {
                    const chunk = @min(rem, sink.len);
                    try readExactFd(fd, sink[0..chunk]);
                    rem -= chunk;
                }
            },
            251 => {
                // SetDesktopSize
                var ds_h: [7]u8 = undefined;
                try readExactFd(fd, &ds_h);
                const new_w: u32 = std.math.clamp(@as(u32, readBe16(ds_h[1..3])), 360, 2048);
                const new_h: u32 = std.math.clamp(@as(u32, readBe16(ds_h[3..5])), 360, 2048);
                const nscreens = ds_h[5];
                var s_idx: u8 = 0;
                while (s_idx < nscreens) : (s_idx += 1) {
                    var scr: [16]u8 = undefined;
                    try readExactFd(fd, &scr);
                }
                if (new_w != width_ptr.* or new_h != height_ptr.*) {
                    const next_pixels = try alloc.alloc(u32, @as(usize, new_w) * @as(usize, new_h));
                    alloc.free(pixels_ptr.*);
                    pixels_ptr.* = next_pixels;
                    width_ptr.* = new_w;
                    height_ptr.* = new_h;
                }
                pending_resize_ack = true;
                dirty = true;
            },
            else => return error.UnsupportedMessage,
        }
    }
}

fn applyAction(io: std.Io, state: *TimerState, cfg: ServerConfig, action: ui_mod.Action) bool {
    const now = nowMs(io);
    switch (action) {
        .none => return false,
        .toggle_run => state.toggleRun(now),
        .reset => state.reset(now),
        .preset_25 => state.selectPreset(25, now),
        .preset_15 => state.selectPreset(15, now),
        .preset_5 => state.selectPreset(5, now),
        .toggle_theme => state.toggleTheme(),
        .keep_candidate => {
            if (cfg.state_path) |sp| state.saveFileAtomic(io, sp) catch {};
            writeActionRequest(io, cfg, "keep");
            return true;
        },
        .rollback_candidate => {
            if (cfg.state_path) |sp| state.saveFileAtomic(io, sp) catch {};
            writeActionRequest(io, cfg, "rollback");
            return true;
        },
    }
    if (cfg.state_path) |sp| {
        state.saveFileAtomic(io, sp) catch {};
    }
    return true;
}

test "extended desktop size rectangle encodes -308 header accurately" {
    const rect = encodeExtendedDesktopSizeRect(960, 540, true);
    try std.testing.expectEqual(@as(u16, 1), readBe16(rect[0..2]));
    try std.testing.expectEqual(@as(u16, 0), readBe16(rect[2..4]));
    try std.testing.expectEqual(@as(u16, 960), readBe16(rect[4..6]));
    try std.testing.expectEqual(@as(u16, 540), readBe16(rect[6..8]));
    const enc: i32 = @bitCast(readBe32(rect[8..12]));
    try std.testing.expectEqual(@as(i32, -308), enc);
    try std.testing.expectEqual(@as(u8, 1), rect[12]);
}
