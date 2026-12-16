const std = @import("std");
const canvas_mod = @import("canvas.zig");
const font = @import("font.zig");
const timer_mod = @import("timer.zig");

const Canvas = canvas_mod.Canvas;
const Rect = canvas_mod.Rect;
const rgb = canvas_mod.rgb;
const TimerState = timer_mod.TimerState;
const Theme = timer_mod.Theme;

pub const ButtonAlign = enum {
    center,
    left,
    right,
};

// Editable UI controls: modify a real control's layout or label, rebuild on device,
// and preview the candidate while preserving live timer state.
pub const TITLE_TEXT: []const u8 = "FOCUS TIMER";
pub const START_LABEL: []const u8 = "START FOCUS";
pub const PAUSE_LABEL: []const u8 = "PAUSE";
pub const RESUME_LABEL: []const u8 = "RESUME";
pub const RESTART_LABEL: []const u8 = "START AGAIN";
pub const RESET_LABEL: []const u8 = "RESET";
pub const PRIMARY_BUTTON_ALIGN: ButtonAlign = .center;

pub const Action = enum {
    none,
    toggle_run,
    reset,
    preset_25,
    preset_15,
    preset_5,
    toggle_theme,
    keep_candidate,
    rollback_candidate,
};

pub const Control = struct {
    id: []const u8,
    label: []const u8,
    action: Action,
    rect: Rect,
    source_file: []const u8,
    source_line: u32,
};

pub const RenderContext = struct {
    release_id: []const u8 = "dev-local",
    trial_id: ?[]const u8 = null,
    build_error: ?[]const u8 = null,
    now_ms: i64 = 0,
};

pub const Layout = struct {
    width: i32,
    height: i32,
    landscape: bool,
    header_rect: Rect,
    badge_rect: Rect,
    card_rect: Rect,
    ring_cx: f32,
    ring_cy: f32,
    ring_radius: f32,
    banner_rect: ?Rect = null,
    trial_rect: ?Rect = null,
    controls: [12]Control = undefined,
    control_count: usize = 0,

    pub fn slice(self: *const Layout) []const Control {
        return self.controls[0..self.control_count];
    }

    pub fn addControl(self: *Layout, c: Control) void {
        if (self.control_count < self.controls.len) {
            self.controls[self.control_count] = c;
            self.control_count += 1;
        }
    }

    pub fn hitTest(self: *const Layout, x: i32, y: i32) ?Control {
        for (self.slice()) |ctrl| {
            if (ctrl.rect.contains(x, y)) return ctrl;
        }
        return null;
    }

    pub fn findControl(self: *const Layout, id: []const u8) ?Control {
        for (self.slice()) |ctrl| {
            if (std.mem.eql(u8, ctrl.id, id)) return ctrl;
        }
        return null;
    }
};

const Palette = struct {
    bg: u32,
    card: u32,
    card_border: u32,
    text: u32,
    muted: u32,
    track: u32,
    accent: u32,
    running: u32,
    paused: u32,
    chip_bg: u32,
    chip_active_bg: u32,
    chip_active_text: u32,
    secondary_bg: u32,
    secondary_border: u32,
    trial_bg: u32,
    trial_border: u32,
    trial_text: u32,
    keep_bg: u32,
    rollback_bg: u32,
    err_bg: u32,
    err_border: u32,
    err_text: u32,
};

fn paletteFor(theme: Theme) Palette {
    return switch (theme) {
        .light => .{
            .bg = rgb(244, 247, 251),
            .card = rgb(255, 255, 255),
            .card_border = rgb(216, 224, 236),
            .text = rgb(19, 30, 48),
            .muted = rgb(91, 105, 130),
            .track = rgb(224, 232, 244),
            .accent = rgb(37, 99, 235),
            .running = rgb(5, 150, 105),
            .paused = rgb(217, 119, 6),
            .chip_bg = rgb(236, 241, 248),
            .chip_active_bg = rgb(37, 99, 235),
            .chip_active_text = rgb(255, 255, 255),
            .secondary_bg = rgb(241, 245, 249),
            .secondary_border = rgb(196, 207, 222),
            .trial_bg = rgb(238, 242, 255),
            .trial_border = rgb(79, 70, 229),
            .trial_text = rgb(49, 46, 129),
            .keep_bg = rgb(5, 150, 105),
            .rollback_bg = rgb(220, 38, 38),
            .err_bg = rgb(254, 242, 242),
            .err_border = rgb(220, 38, 38),
            .err_text = rgb(153, 27, 27),
        },
        .dark => .{
            .bg = rgb(15, 23, 42),
            .card = rgb(30, 41, 59),
            .card_border = rgb(51, 65, 85),
            .text = rgb(248, 250, 252),
            .muted = rgb(148, 163, 184),
            .track = rgb(51, 65, 85),
            .accent = rgb(59, 130, 246),
            .running = rgb(16, 185, 129),
            .paused = rgb(245, 158, 11),
            .chip_bg = rgb(39, 53, 73),
            .chip_active_bg = rgb(59, 130, 246),
            .chip_active_text = rgb(255, 255, 255),
            .secondary_bg = rgb(39, 53, 73),
            .secondary_border = rgb(71, 85, 105),
            .trial_bg = rgb(30, 27, 75),
            .trial_border = rgb(129, 140, 248),
            .trial_text = rgb(224, 231, 255),
            .keep_bg = rgb(16, 185, 129),
            .rollback_bg = rgb(239, 68, 68),
            .err_bg = rgb(69, 10, 10),
            .err_border = rgb(248, 113, 113),
            .err_text = rgb(254, 202, 202),
        },
    };
}

pub fn primaryLabelFor(state: *const TimerState) []const u8 {
    return switch (state.status) {
        .idle => START_LABEL,
        .running => PAUSE_LABEL,
        .paused => RESUME_LABEL,
        .completed => RESTART_LABEL,
    };
}

pub fn computeLayout(width_u: u32, height_u: u32, state: *const TimerState, ctx: RenderContext) Layout {
    const w: i32 = @intCast(@max(width_u, 360));
    const h: i32 = @intCast(@max(height_u, 360));
    const landscape = w > h;
    const pad: i32 = if (landscape) 20 else 24;

    var layout = Layout{
        .width = w,
        .height = h,
        .landscape = landscape,
        .header_rect = .{ .x = pad, .y = 14, .w = w - pad * 2, .h = 44 },
        .badge_rect = .{ .x = pad, .y = 14, .w = 120, .h = 34 },
        .card_rect = .{ .x = pad, .y = 70, .w = w - pad * 2, .h = h - 90 },
        .ring_cx = @as(f32, @floatFromInt(w)) * 0.5,
        .ring_cy = @as(f32, @floatFromInt(h)) * 0.4,
        .ring_radius = 100.0,
    };

    // Theme toggle button at top-right of header.
    const theme_w: i32 = 104;
    const theme_h: i32 = 36;
    const theme_rect = Rect{
        .x = w - pad - theme_w,
        .y = layout.header_rect.y + 4,
        .w = theme_w,
        .h = theme_h,
    };
    layout.addControl(.{
        .id = "theme_toggle",
        .label = if (state.theme == .light) "DARK" else "LIGHT",
        .action = .toggle_theme,
        .rect = theme_rect,
        .source_file = "src/ui.zig",
        .source_line = 166,
    });
    layout.badge_rect = .{
        .x = theme_rect.x - 118,
        .y = layout.header_rect.y + 7,
        .w = 106,
        .h = 30,
    };

    var content_top: i32 = layout.header_rect.y + layout.header_rect.h + 10;
    var content_bottom: i32 = h - 16;

    // Optional non-blocking build error banner at top of content area.
    if (ctx.build_error != null) {
        const bh: i32 = if (landscape) 50 else 56;
        layout.banner_rect = .{ .x = pad, .y = content_top, .w = w - pad * 2, .h = bh };
        content_top += bh + 10;
    }

    // Optional candidate trial bar at bottom with Keep / Undo buttons.
    if (ctx.trial_id != null) {
        const th: i32 = if (landscape) 60 else 66;
        const ty = content_bottom - th;
        layout.trial_rect = .{ .x = pad, .y = ty, .w = w - pad * 2, .h = th };
        const btn_h: i32 = 42;
        const btn_w: i32 = 96;
        const btn_y = ty + @divTrunc(th - btn_h, 2);
        const undo_rect = Rect{ .x = pad + (w - pad * 2) - 12 - btn_w, .y = btn_y, .w = btn_w, .h = btn_h };
        const keep_rect = Rect{ .x = undo_rect.x - 10 - btn_w, .y = btn_y, .w = btn_w, .h = btn_h };
        layout.addControl(.{
            .id = "trial_keep",
            .label = "KEEP",
            .action = .keep_candidate,
            .rect = keep_rect,
            .source_file = "src/ui.zig",
            .source_line = 205,
        });
        layout.addControl(.{
            .id = "trial_rollback",
            .label = "UNDO",
            .action = .rollback_candidate,
            .rect = undo_rect,
            .source_file = "src/ui.zig",
            .source_line = 213,
        });
        content_bottom = ty - 10;
    }

    layout.card_rect = .{
        .x = pad,
        .y = content_top,
        .w = w - pad * 2,
        .h = @max(220, content_bottom - content_top),
    };

    const inner_pad: i32 = if (landscape) 24 else 22;
    const card = layout.card_rect;
    const p_label = primaryLabelFor(state);

    if (landscape) {
        // Two-column responsive landscape layout.
        const left_w = @divTrunc(card.w * 46, 100);
        const right_x = card.x + left_w + 14;
        const right_w = card.x + card.w - inner_pad - right_x;

        layout.ring_cx = @as(f32, @floatFromInt(card.x + @divTrunc(left_w, 2)));
        layout.ring_cy = @as(f32, @floatFromInt(card.y + @divTrunc(card.h, 2)));
        const max_r = @min(@divTrunc(left_w, 2) - 24, @divTrunc(card.h, 2) - 24);
        layout.ring_radius = @floatFromInt(@max(64, @min(138, max_r)));

        // Presets row on right column.
        const chip_h: i32 = 42;
        const chip_gap: i32 = 10;
        const chip_w = @divTrunc(right_w - chip_gap * 2, 3);
        const chip_y = card.y + @divTrunc(card.h, 2) - 78;
        const preset_labels = [_][]const u8{ "25M", "15M", "5M" };
        const preset_ids = [_][]const u8{ "preset_25", "preset_15", "preset_5" };
        const preset_actions = [_]Action{ .preset_25, .preset_15, .preset_5 };
        for (0..3) |i| {
            const idx: i32 = @intCast(i);
            layout.addControl(.{
                .id = preset_ids[i],
                .label = preset_labels[i],
                .action = preset_actions[i],
                .rect = .{
                    .x = right_x + idx * (chip_w + chip_gap),
                    .y = chip_y,
                    .w = chip_w,
                    .h = chip_h,
                },
                .source_file = "src/ui.zig",
                .source_line = 250,
            });
        }

        // Action area on right column, honoring PRIMARY_BUTTON_ALIGN.
        const action_y = chip_y + chip_h + 22;
        const btn_h: i32 = 54;
        const pri_w = @min(220, @divTrunc(right_w * 60, 100));
        const rst_w = @min(120, right_w - pri_w - 12);
        const pair = computeActionRects(right_x, right_w, action_y, pri_w, rst_w, btn_h, 12, true);
        layout.addControl(.{
            .id = "primary_action",
            .label = p_label,
            .action = .toggle_run,
            .rect = pair.primary,
            .source_file = "src/ui.zig",
            .source_line = 24,
        });
        layout.addControl(.{
            .id = "reset_action",
            .label = RESET_LABEL,
            .action = .reset,
            .rect = pair.reset,
            .source_file = "src/ui.zig",
            .source_line = 23,
        });
    } else {
        // Portrait vertical stack.
        const inner_x = card.x + inner_pad;
        const inner_w = card.w - inner_pad * 2;
        const avail_h = card.h;

        const ring_r: i32 = @max(68, @min(136, @min(@divTrunc(inner_w, 2) - 18, @divTrunc(avail_h * 22, 100))));
        layout.ring_radius = @floatFromInt(ring_r);
        layout.ring_cx = @as(f32, @floatFromInt(card.x + @divTrunc(card.w, 2)));
        layout.ring_cy = @as(f32, @floatFromInt(card.y + 30 + ring_r));

        const chip_y = card.y + 30 + ring_r * 2 + 28;
        const chip_h: i32 = 44;
        const chip_gap: i32 = 12;
        const chip_w = @divTrunc(inner_w - chip_gap * 2, 3);
        const preset_labels = [_][]const u8{ "25M", "15M", "5M" };
        const preset_ids = [_][]const u8{ "preset_25", "preset_15", "preset_5" };
        const preset_actions = [_]Action{ .preset_25, .preset_15, .preset_5 };
        for (0..3) |i| {
            const idx: i32 = @intCast(i);
            layout.addControl(.{
                .id = preset_ids[i],
                .label = preset_labels[i],
                .action = preset_actions[i],
                .rect = .{
                    .x = inner_x + idx * (chip_w + chip_gap),
                    .y = chip_y,
                    .w = chip_w,
                    .h = chip_h,
                },
                .source_file = "src/ui.zig",
                .source_line = 296,
            });
        }

        const action_y = chip_y + chip_h + 24;
        const btn_h: i32 = 56;
        const pri_w = @min(240, @divTrunc(inner_w * 58, 100));
        const rst_w = @min(126, inner_w - pri_w - 14);
        const pair = computeActionRects(inner_x, inner_w, action_y, pri_w, rst_w, btn_h, 14, false);
        layout.addControl(.{
            .id = "primary_action",
            .label = p_label,
            .action = .toggle_run,
            .rect = pair.primary,
            .source_file = "src/ui.zig",
            .source_line = 24,
        });
        layout.addControl(.{
            .id = "reset_action",
            .label = RESET_LABEL,
            .action = .reset,
            .rect = pair.reset,
            .source_file = "src/ui.zig",
            .source_line = 23,
        });
    }

    return layout;
}

const ActionPair = struct {
    primary: Rect,
    reset: Rect,
};

fn computeActionRects(
    area_x: i32,
    area_w: i32,
    y: i32,
    pri_w: i32,
    rst_w: i32,
    btn_h: i32,
    gap: i32,
    single_row_preferred: bool,
) ActionPair {
    return switch (PRIMARY_BUTTON_ALIGN) {
        .center => blk: {
            if (single_row_preferred) {
                const total_w = pri_w + gap + rst_w;
                const start_x = area_x + @divTrunc(area_w - total_w, 2);
                break :blk .{
                    .primary = .{ .x = start_x, .y = y, .w = pri_w, .h = btn_h },
                    .reset = .{ .x = start_x + pri_w + gap, .y = y, .w = rst_w, .h = btn_h },
                };
            }
            const pri_x = area_x + @divTrunc(area_w - pri_w, 2);
            const rst_x = area_x + @divTrunc(area_w - rst_w, 2);
            break :blk .{
                .primary = .{ .x = pri_x, .y = y, .w = pri_w, .h = btn_h },
                .reset = .{ .x = rst_x, .y = y + btn_h + 14, .w = rst_w, .h = 46 },
            };
        },
        .left => .{
            .primary = .{ .x = area_x, .y = y, .w = pri_w, .h = btn_h },
            .reset = .{ .x = area_x + area_w - rst_w, .y = y, .w = rst_w, .h = btn_h },
        },
        .right => .{
            .reset = .{ .x = area_x, .y = y, .w = rst_w, .h = btn_h },
            .primary = .{ .x = area_x + area_w - pri_w, .y = y, .w = pri_w, .h = btn_h },
        },
    };
}

pub fn render(canvas: *Canvas, state: *const TimerState, ctx: RenderContext) Layout {
    const layout = computeLayout(canvas.width, canvas.height, state, ctx);
    const pal = paletteFor(state.theme);

    canvas.clear(pal.bg);

    // Header: app title, role badge, and theme toggle.
    canvas.drawText(layout.header_rect.x, layout.header_rect.y + 12, TITLE_TEXT, 3, pal.text);

    const is_trial = ctx.trial_id != null;
    const badge_bg = if (is_trial) pal.trial_border else pal.chip_bg;
    const badge_fg = if (is_trial) rgb(255, 255, 255) else pal.muted;
    canvas.fillRoundedRect(layout.badge_rect, 15, badge_bg);
    canvas.drawTextCentered(layout.badge_rect, if (is_trial) "TRIAL" else "STABLE", 2, badge_fg);

    // Optional build error banner.
    if (layout.banner_rect) |br| {
        canvas.fillRoundedRect(br, 14, pal.err_bg);
        canvas.strokeRoundedRect(br, 14, 2.0, pal.err_border);
        const err_msg = ctx.build_error orelse "Build failed; running stable";
        const max_chars: usize = @intCast(@max(16, @divTrunc(br.w - 32, 12)));
        const shown = err_msg[0..@min(err_msg.len, max_chars)];
        canvas.drawText(br.x + 16, br.y + 10, "BUILD FAILED - STABLE KEPT", 2, pal.err_border);
        canvas.drawText(br.x + 16, br.y + 30, shown, 2, pal.err_text);
    }

    // Main elevated card.
    canvas.fillRoundedRect(layout.card_rect, 24, pal.card);
    canvas.strokeRoundedRect(layout.card_rect, 24, 1.5, pal.card_border);

    // Progress ring + hero MM:SS countdown.
    const ring_accent = switch (state.status) {
        .running => pal.running,
        .paused => pal.paused,
        .idle, .completed => pal.accent,
    };
    const progress = state.progressFraction(ctx.now_ms);
    canvas.drawProgressRing(
        layout.ring_cx,
        layout.ring_cy,
        layout.ring_radius,
        @max(10.0, layout.ring_radius * 0.11),
        progress,
        pal.track,
        ring_accent,
    );

    var clock: [5]u8 = undefined;
    state.formatClock(ctx.now_ms, &clock);
    const digit_h = layout.ring_radius * 0.44;
    canvas.drawHeroClock(layout.ring_cx, layout.ring_cy - 10.0, digit_h, &clock, pal.text);

    const status_text: []const u8 = switch (state.status) {
        .idle => "READY",
        .running => "FOCUSING",
        .paused => "PAUSED",
        .completed => "COMPLETED",
    };
    const status_w = font.measureText(status_text, 2);
    const status_x: i32 = @as(i32, @intFromFloat(layout.ring_cx)) - @divTrunc(status_w, 2);
    const status_y: i32 = @as(i32, @intFromFloat(layout.ring_cy + digit_h * 0.55));
    canvas.drawText(status_x, status_y, status_text, 2, ring_accent);

    // Completed session counter & release id caption inside card footer.
    var sess_buf: [64]u8 = undefined;
    const sess_line = std.fmt.bufPrint(&sess_buf, "SESSIONS: {d}  |  {s}", .{
        state.completed_sessions,
        ctx.release_id[0..@min(ctx.release_id.len, 18)],
    }) catch "SESSIONS";
    const cap_rect = Rect{
        .x = layout.card_rect.x + 16,
        .y = layout.card_rect.y + layout.card_rect.h - 32,
        .w = layout.card_rect.w - 32,
        .h = 20,
    };
    canvas.drawTextCentered(cap_rect, sess_line, 2, pal.muted);

    // Optional candidate trial bar.
    if (layout.trial_rect) |tr| {
        canvas.fillRoundedRect(tr, 16, pal.trial_bg);
        canvas.strokeRoundedRect(tr, 16, 2.0, pal.trial_border);
        var label_buf: [64]u8 = undefined;
        const tid = ctx.trial_id orelse "candidate";
        const keep_x = if (layout.findControl("trial_keep")) |kc| kc.rect.x else (tr.x + tr.w - 220);
        const avail_px = @max(84, keep_x - (tr.x + 16) - 16);
        const max_total_chars: usize = @intCast(@max(8, @divTrunc(avail_px, 12)));
        const prefix = "TRIAL ";
        const max_id_chars = if (max_total_chars > prefix.len) max_total_chars - prefix.len else 4;
        const short_id = tid[0..@min(tid.len, max_id_chars)];
        const tline = std.fmt.bufPrint(&label_buf, "{s}{s}", .{ prefix, short_id }) catch "TRIAL";
        canvas.drawText(tr.x + 16, tr.y + @divTrunc(tr.h - 14, 2), tline, 2, pal.trial_text);
    }

    // Render all interactive controls.
    for (layout.slice()) |ctrl| {
        switch (ctrl.action) {
            .toggle_theme => {
                canvas.fillRoundedRect(ctrl.rect, 18, pal.secondary_bg);
                canvas.strokeRoundedRect(ctrl.rect, 18, 1.5, pal.secondary_border);
                canvas.drawTextCentered(ctrl.rect, ctrl.label, 2, pal.text);
            },
            .preset_25, .preset_15, .preset_5 => {
                const mins: u32 = switch (ctrl.action) {
                    .preset_25 => 25,
                    .preset_15 => 15,
                    .preset_5 => 5,
                    else => 25,
                };
                const selected = state.preset_sec == mins * 60;
                canvas.fillRoundedRect(ctrl.rect, 14, if (selected) pal.chip_active_bg else pal.chip_bg);
                canvas.drawTextCentered(
                    ctrl.rect,
                    ctrl.label,
                    2,
                    if (selected) pal.chip_active_text else pal.text,
                );
            },
            .toggle_run => {
                canvas.fillRoundedRect(ctrl.rect, 18, ring_accent);
                canvas.drawTextCentered(ctrl.rect, ctrl.label, 2, rgb(255, 255, 255));
            },
            .reset => {
                canvas.fillRoundedRect(ctrl.rect, 16, pal.secondary_bg);
                canvas.strokeRoundedRect(ctrl.rect, 16, 1.5, pal.secondary_border);
                canvas.drawTextCentered(ctrl.rect, ctrl.label, 2, pal.text);
            },
            .keep_candidate => {
                canvas.fillRoundedRect(ctrl.rect, 12, pal.keep_bg);
                canvas.drawTextCentered(ctrl.rect, ctrl.label, 2, rgb(255, 255, 255));
            },
            .rollback_candidate => {
                canvas.fillRoundedRect(ctrl.rect, 12, pal.rollback_bg);
                canvas.drawTextCentered(ctrl.rect, ctrl.label, 2, rgb(255, 255, 255));
            },
            .none => {},
        }
    }

    return layout;
}

pub fn writeControlsJson(
    alloc: std.mem.Allocator,
    layout: *const Layout,
    state: *const TimerState,
    ctx: RenderContext,
) ![]u8 {
    var out = std.ArrayList(u8).empty;
    errdefer out.deinit(alloc);

    var clock: [5]u8 = undefined;
    state.formatClock(ctx.now_ms, &clock);
    const orientation = if (layout.landscape) "landscape" else "portrait";
    const role = if (ctx.trial_id != null) "candidate" else "stable";
    const align_str = @tagName(PRIMARY_BUTTON_ALIGN);

    var head_buf: [512]u8 = undefined;
    const head = try std.fmt.bufPrint(
        &head_buf,
        "{{\n" ++
            "  \"schema\": 1,\n" ++
            "  \"title\": \"{s}\",\n" ++
            "  \"release_id\": \"{s}\",\n" ++
            "  \"role\": \"{s}\",\n" ++
            "  \"primary_align\": \"{s}\",\n" ++
            "  \"theme\": \"{s}\",\n" ++
            "  \"timer_status\": \"{s}\",\n" ++
            "  \"clock\": \"{s}\",\n" ++
            "  \"viewport\": {{\"width\": {d}, \"height\": {d}, \"orientation\": \"{s}\"}},\n" ++
            "  \"controls\": [\n",
        .{
            TITLE_TEXT,
            ctx.release_id,
            role,
            align_str,
            state.theme.toString(),
            state.status.toString(),
            &clock,
            layout.width,
            layout.height,
            orientation,
        },
    );
    try out.appendSlice(alloc, head);

    const ctrls = layout.slice();
    for (ctrls, 0..) |c, idx| {
        var line_buf: [320]u8 = undefined;
        const comma = if (idx + 1 < ctrls.len) "," else "";
        const entry = try std.fmt.bufPrint(
            &line_buf,
            "    {{\"id\": \"{s}\", \"label\": \"{s}\", \"action\": \"{s}\", " ++
                "\"rect\": {{\"x\": {d}, \"y\": {d}, \"w\": {d}, \"h\": {d}}}, " ++
                "\"source_file\": \"{s}\", \"source_line\": {d}}}{s}\n",
            .{
                c.id,
                c.label,
                @tagName(c.action),
                c.rect.x,
                c.rect.y,
                c.rect.w,
                c.rect.h,
                c.source_file,
                c.source_line,
                comma,
            },
        );
        try out.appendSlice(alloc, entry);
    }

    try out.appendSlice(alloc, "  ]\n}\n");
    return out.toOwnedSlice(alloc);
}

fn verifyLayoutInvariants(layout: *const Layout) !void {
    const ctrls = layout.slice();
    try std.testing.expect(ctrls.len >= 6);
    for (ctrls, 0..) |a, i| {
        try std.testing.expect(a.rect.inside(layout.width, layout.height));
        for (ctrls[i + 1 ..]) |b| {
            try std.testing.expect(!a.rect.intersects(b.rect));
        }
    }
}

test "portrait and landscape layouts have no overlapping controls in all states" {
    const cases = [_]struct { w: u32, h: u32, trial: ?[]const u8, err: ?[]const u8 }{
        .{ .w = 540, .h = 960, .trial = null, .err = null },
        .{ .w = 960, .h = 540, .trial = null, .err = null },
        .{ .w = 540, .h = 960, .trial = "rel-0002-cand", .err = null },
        .{ .w = 960, .h = 540, .trial = "rel-0002-cand", .err = null },
        .{ .w = 540, .h = 960, .trial = null, .err = "src/ui.zig:18: expected token" },
        .{ .w = 960, .h = 540, .trial = null, .err = "src/ui.zig:18: expected token" },
    };
    var st = TimerState{};
    st.start(1000);
    for (cases) |c| {
        const lay = computeLayout(c.w, c.h, &st, .{
            .release_id = "rel-0001-test",
            .trial_id = c.trial,
            .build_error = c.err,
            .now_ms = 5000,
        });
        try verifyLayoutInvariants(&lay);
        const pri = lay.findControl("primary_action") orelse return error.MissingPrimary;
        const hit = lay.hitTest(pri.rect.x + @divTrunc(pri.rect.w, 2), pri.rect.y + @divTrunc(pri.rect.h, 2));
        try std.testing.expect(hit != null);
        try std.testing.expectEqual(Action.toggle_run, hit.?.action);
    }
}

test "controls json exports primary action metadata for future selection" {
    const alloc = std.testing.allocator;
    var st = TimerState{};
    const lay = computeLayout(540, 960, &st, .{ .release_id = "rel-0001-base" });
    const json = try writeControlsJson(alloc, &lay, &st, .{ .release_id = "rel-0001-base" });
    defer alloc.free(json);
    try std.testing.expect(std.mem.indexOf(u8, json, "\"id\": \"primary_action\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, json, "\"source_file\": \"src/ui.zig\"") != null);
}
