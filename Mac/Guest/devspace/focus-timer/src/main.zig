const std = @import("std");
const builtin = @import("builtin");
const canvas_mod = @import("canvas.zig");
const png_mod = @import("png.zig");
const rfb_mod = @import("rfb.zig");
const timer_mod = @import("timer.zig");
const ui_mod = @import("ui.zig");

const TimerState = timer_mod.TimerState;
const Theme = timer_mod.Theme;

fn writeStdout(text: []const u8) void {
    var off: usize = 0;
    while (off < text.len) {
        const chunk = text[off..];
        if (builtin.os.tag == .linux) {
            const rc = std.os.linux.write(1, chunk.ptr, chunk.len);
            if (std.posix.errno(rc) != .SUCCESS or rc == 0) break;
            off += rc;
        } else {
            const rc = std.c.write(1, chunk.ptr, chunk.len);
            if (rc <= 0) break;
            off += @intCast(rc);
        }
    }
}

pub fn main(init: std.process.Init) !void {
    const gpa = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var state_path: ?[]const u8 = null;
    var serve_rfb_path: ?[]const u8 = null;
    var render_png_path: ?[]const u8 = null;
    var controls_out_path: ?[]const u8 = null;
    var action_req_path: ?[]const u8 = null;
    var build_error_file: ?[]const u8 = null;
    var build_error_inline: ?[]const u8 = null;
    var release_id: []const u8 = "dev-local";
    var trial_id: ?[]const u8 = null;
    var trial_nonce: ?[]const u8 = null;
    var action_arg: ?[]const u8 = null;
    var theme_override: ?Theme = null;
    var width: u32 = 540;
    var height: u32 = 960;
    var fixed_now_ms: ?i64 = null;
    var show_status = false;

    var i: usize = 1;
    while (i < args.len) : (i += 1) {
        const arg = args[i];
        if (std.mem.eql(u8, arg, "--state") and i + 1 < args.len) {
            i += 1;
            state_path = args[i];
        } else if (std.mem.eql(u8, arg, "--serve-rfb") and i + 1 < args.len) {
            i += 1;
            serve_rfb_path = args[i];
        } else if (std.mem.eql(u8, arg, "--render-png") and i + 1 < args.len) {
            i += 1;
            render_png_path = args[i];
        } else if (std.mem.eql(u8, arg, "--controls-out") and i + 1 < args.len) {
            i += 1;
            controls_out_path = args[i];
        } else if (std.mem.eql(u8, arg, "--action-req") and i + 1 < args.len) {
            i += 1;
            action_req_path = args[i];
        } else if (std.mem.eql(u8, arg, "--build-error-file") and i + 1 < args.len) {
            i += 1;
            build_error_file = args[i];
        } else if (std.mem.eql(u8, arg, "--build-error") and i + 1 < args.len) {
            i += 1;
            build_error_inline = args[i];
        } else if (std.mem.eql(u8, arg, "--release-id") and i + 1 < args.len) {
            i += 1;
            release_id = args[i];
        } else if (std.mem.eql(u8, arg, "--trial-id") and i + 1 < args.len) {
            i += 1;
            trial_id = args[i];
        } else if (std.mem.eql(u8, arg, "--trial-nonce") and i + 1 < args.len) {
            i += 1;
            trial_nonce = args[i];
        } else if (std.mem.eql(u8, arg, "--action") and i + 1 < args.len) {
            i += 1;
            action_arg = args[i];
        } else if (std.mem.eql(u8, arg, "--theme") and i + 1 < args.len) {
            i += 1;
            theme_override = Theme.fromString(args[i]);
        } else if (std.mem.eql(u8, arg, "--width") and i + 1 < args.len) {
            i += 1;
            width = std.fmt.parseInt(u32, args[i], 10) catch width;
        } else if (std.mem.eql(u8, arg, "--height") and i + 1 < args.len) {
            i += 1;
            height = std.fmt.parseInt(u32, args[i], 10) catch height;
        } else if (std.mem.eql(u8, arg, "--fixed-now-ms") and i + 1 < args.len) {
            i += 1;
            fixed_now_ms = std.fmt.parseInt(i64, args[i], 10) catch null;
        } else if (std.mem.eql(u8, arg, "--status")) {
            show_status = true;
        }
    }

    var state = if (state_path) |sp| TimerState.loadFile(io, sp) else TimerState{};
    if (theme_override) |th| state.theme = th;

    const now_ms = fixed_now_ms orelse std.Io.Clock.real.now(io).toMilliseconds();

    if (action_arg) |act| {
        if (std.mem.eql(u8, act, "start")) {
            state.start(now_ms);
        } else if (std.mem.eql(u8, act, "pause")) {
            state.pause(now_ms);
        } else if (std.mem.eql(u8, act, "resume")) {
            state.resumeTimer(now_ms);
        } else if (std.mem.eql(u8, act, "toggle")) {
            state.toggleRun(now_ms);
        } else if (std.mem.eql(u8, act, "reset")) {
            state.reset(now_ms);
        } else if (std.mem.eql(u8, act, "theme:light")) {
            state.theme = .light;
        } else if (std.mem.eql(u8, act, "theme:dark")) {
            state.theme = .dark;
        } else if (std.mem.startsWith(u8, act, "preset:")) {
            const mins = std.fmt.parseInt(u32, act[7..], 10) catch 25;
            state.selectPreset(mins, now_ms);
        } else if (std.mem.startsWith(u8, act, "note:")) {
            state.setNote(act[5..]);
        }
        if (state_path) |sp| {
            try state.saveFileAtomic(io, sp);
        }
    }

    if (serve_rfb_path) |sock| {
        try rfb_mod.runServer(gpa, io, &state, .{
            .socket_path = sock,
            .state_path = state_path,
            .controls_path = controls_out_path,
            .action_req_path = action_req_path,
            .build_error_file = build_error_file,
            .build_error_inline = build_error_inline,
            .release_id = release_id,
            .trial_id = trial_id,
            .trial_nonce = trial_nonce,
            .initial_width = width,
            .initial_height = height,
        });
        return;
    }

    if (render_png_path) |png_path| {
        var err_buf: [512]u8 = undefined;
        var berr = build_error_inline;
        if (berr == null) {
            if (build_error_file) |ef| {
                if (std.Io.Dir.cwd().readFile(io, ef, &err_buf)) |data| {
                    const trimmed = std.mem.trim(u8, data, " \t\r\n");
                    if (trimmed.len > 0) berr = trimmed;
                } else |_| {}
            }
        }
        const ctx = ui_mod.RenderContext{
            .release_id = release_id,
            .trial_id = trial_id,
            .build_error = berr,
            .now_ms = now_ms,
        };
        const pixels = try gpa.alloc(u32, @as(usize, width) * @as(usize, height));
        defer gpa.free(pixels);
        var canvas = canvas_mod.Canvas{ .width = width, .height = height, .pixels = pixels };
        const lay = ui_mod.render(&canvas, &state, ctx);
        const encoded = try png_mod.encodeRgba(gpa, width, height, pixels);
        defer gpa.free(encoded);
        try std.Io.Dir.cwd().writeFile(io, .{ .sub_path = png_path, .data = encoded });
        if (controls_out_path) |cp| {
            const cjson = try ui_mod.writeControlsJson(gpa, &lay, &state, ctx);
            defer gpa.free(cjson);
            try std.Io.Dir.cwd().writeFile(io, .{ .sub_path = cp, .data = cjson });
        }
        return;
    }

    if (show_status or action_arg != null) {
        var clock: [5]u8 = undefined;
        state.formatClock(now_ms, &clock);
        var out_buf: [512]u8 = undefined;
        const line = try std.fmt.bufPrint(
            &out_buf,
            "{{\"status\":\"{s}\",\"clock\":\"{s}\",\"remaining_ms\":{d},\"preset_sec\":{d}," ++
                "\"completed_sessions\":{d},\"theme\":\"{s}\",\"primary_align\":\"{s}\"," ++
                "\"primary_label\":\"{s}\",\"release_id\":\"{s}\"}}\n",
            .{
                state.status.toString(),
                &clock,
                state.effectiveRemainingMs(now_ms),
                state.preset_sec,
                state.completed_sessions,
                state.theme.toString(),
                @tagName(ui_mod.PRIMARY_BUTTON_ALIGN),
                ui_mod.primaryLabelFor(&state),
                release_id,
            },
        );
        writeStdout(line);
        return;
    }

    writeStdout("focus-timer: pass --serve-rfb <sock>, --render-png <png>, --action <op>, or --status\n");
}

test {
    _ = timer_mod;
    _ = png_mod;
    _ = ui_mod;
    _ = rfb_mod;
}
