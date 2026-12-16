const std = @import("std");
const font = @import("font.zig");

/// Packs R, G, B, A into little-endian RGBA8888 (`0xAABBGGRR`), matching
/// OpenHarmony's `NATIVEBUFFER_PIXEL_FMT_RGBA_8888` and `rfb.h`.
pub inline fn rgba(r: u8, g: u8, b: u8, a: u8) u32 {
    return (@as(u32, a) << 24) | (@as(u32, b) << 16) | (@as(u32, g) << 8) | @as(u32, r);
}

pub inline fn rgb(r: u8, g: u8, b: u8) u32 {
    return rgba(r, g, b, 255);
}

pub const Rect = struct {
    x: i32,
    y: i32,
    w: i32,
    h: i32,

    pub fn contains(self: Rect, px: i32, py: i32) bool {
        return px >= self.x and px < self.x + self.w and py >= self.y and py < self.y + self.h;
    }

    pub fn intersects(self: Rect, other: Rect) bool {
        return self.x < other.x + other.w and
            other.x < self.x + self.w and
            self.y < other.y + other.h and
            other.y < self.y + self.h;
    }

    pub fn inside(self: Rect, bounds_w: i32, bounds_h: i32) bool {
        return self.x >= 0 and self.y >= 0 and self.w > 0 and self.h > 0 and
            self.x + self.w <= bounds_w and self.y + self.h <= bounds_h;
    }
};

pub const Canvas = struct {
    width: u32,
    height: u32,
    pixels: []u32,

    pub fn clear(self: *Canvas, color: u32) void {
        @memset(self.pixels[0 .. @as(usize, self.width) * @as(usize, self.height)], color);
    }

    pub inline fn blendPixel(self: *Canvas, x: i32, y: i32, color: u32, cov: f32) void {
        if (x < 0 or y < 0 or x >= @as(i32, @intCast(self.width)) or y >= @as(i32, @intCast(self.height))) return;
        if (cov <= 0.0) return;
        const src_a: f32 = @as(f32, @floatFromInt((color >> 24) & 0xff)) / 255.0;
        const alpha = @min(1.0, src_a * cov);
        const idx: usize = @as(usize, @intCast(y)) * @as(usize, self.width) + @as(usize, @intCast(x));
        if (alpha >= 0.999) {
            self.pixels[idx] = color | 0xff000000;
            return;
        }
        const dst = self.pixels[idx];
        const sr: f32 = @floatFromInt(color & 0xff);
        const sg: f32 = @floatFromInt((color >> 8) & 0xff);
        const sb: f32 = @floatFromInt((color >> 16) & 0xff);
        const dr: f32 = @floatFromInt(dst & 0xff);
        const dg: f32 = @floatFromInt((dst >> 8) & 0xff);
        const db: f32 = @floatFromInt((dst >> 16) & 0xff);
        const inv = 1.0 - alpha;
        const or_: u8 = @intFromFloat(@min(255.0, sr * alpha + dr * inv));
        const og: u8 = @intFromFloat(@min(255.0, sg * alpha + dg * inv));
        const ob: u8 = @intFromFloat(@min(255.0, sb * alpha + db * inv));
        self.pixels[idx] = rgb(or_, og, ob);
    }

    pub fn fillRect(self: *Canvas, r: Rect, color: u32) void {
        const x0 = @max(0, r.x);
        const y0 = @max(0, r.y);
        const x1 = @min(@as(i32, @intCast(self.width)), r.x + r.w);
        const y1 = @min(@as(i32, @intCast(self.height)), r.y + r.h);
        if (x0 >= x1 or y0 >= y1) return;
        const a = (color >> 24) & 0xff;
        if (a == 255) {
            var y = y0;
            while (y < y1) : (y += 1) {
                const row = self.pixels[@as(usize, @intCast(y)) * self.width ..];
                @memset(row[@intCast(x0)..@intCast(x1)], color);
            }
        } else {
            var y = y0;
            while (y < y1) : (y += 1) {
                var x = x0;
                while (x < x1) : (x += 1) {
                    self.blendPixel(x, y, color, 1.0);
                }
            }
        }
    }

    pub fn fillRoundedRect(self: *Canvas, r: Rect, radius_in: i32, color: u32) void {
        if (r.w <= 0 or r.h <= 0) return;
        const rad = @min(radius_in, @min(@divTrunc(r.w, 2), @divTrunc(r.h, 2)));
        const x0 = @max(0, r.x - 1);
        const y0 = @max(0, r.y - 1);
        const x1 = @min(@as(i32, @intCast(self.width)), r.x + r.w + 1);
        const y1 = @min(@as(i32, @intCast(self.height)), r.y + r.h + 1);
        const cx = @as(f32, @floatFromInt(r.x)) + @as(f32, @floatFromInt(r.w)) * 0.5;
        const cy = @as(f32, @floatFromInt(r.y)) + @as(f32, @floatFromInt(r.h)) * 0.5;
        const hx = @as(f32, @floatFromInt(r.w)) * 0.5 - @as(f32, @floatFromInt(rad));
        const hy = @as(f32, @floatFromInt(r.h)) * 0.5 - @as(f32, @floatFromInt(rad));
        const rf: f32 = @floatFromInt(rad);

        var y = y0;
        while (y < y1) : (y += 1) {
            const py = @as(f32, @floatFromInt(y)) + 0.5;
            const qy = @abs(py - cy) - hy;
            var x = x0;
            while (x < x1) : (x += 1) {
                const px = @as(f32, @floatFromInt(x)) + 0.5;
                const qx = @abs(px - cx) - hx;
                const ox = @max(qx, 0.0);
                const oy = @max(qy, 0.0);
                const dist = @sqrt(ox * ox + oy * oy) + @min(@max(qx, qy), 0.0) - rf;
                if (dist <= -0.5) {
                    self.blendPixel(x, y, color, 1.0);
                } else if (dist < 0.5) {
                    self.blendPixel(x, y, color, 0.5 - dist);
                }
            }
        }
    }

    pub fn strokeRoundedRect(self: *Canvas, r: Rect, radius_in: i32, thickness: f32, color: u32) void {
        if (r.w <= 0 or r.h <= 0) return;
        const rad = @min(radius_in, @min(@divTrunc(r.w, 2), @divTrunc(r.h, 2)));
        const x0 = @max(0, r.x - 2);
        const y0 = @max(0, r.y - 2);
        const x1 = @min(@as(i32, @intCast(self.width)), r.x + r.w + 2);
        const y1 = @min(@as(i32, @intCast(self.height)), r.y + r.h + 2);
        const cx = @as(f32, @floatFromInt(r.x)) + @as(f32, @floatFromInt(r.w)) * 0.5;
        const cy = @as(f32, @floatFromInt(r.y)) + @as(f32, @floatFromInt(r.h)) * 0.5;
        const hx = @as(f32, @floatFromInt(r.w)) * 0.5 - @as(f32, @floatFromInt(rad));
        const hy = @as(f32, @floatFromInt(r.h)) * 0.5 - @as(f32, @floatFromInt(rad));
        const rf: f32 = @floatFromInt(rad);
        const half_t = thickness * 0.5;

        var y = y0;
        while (y < y1) : (y += 1) {
            const py = @as(f32, @floatFromInt(y)) + 0.5;
            const qy = @abs(py - cy) - hy;
            var x = x0;
            while (x < x1) : (x += 1) {
                const px = @as(f32, @floatFromInt(x)) + 0.5;
                const qx = @abs(px - cx) - hx;
                const ox = @max(qx, 0.0);
                const oy = @max(qy, 0.0);
                const dist = @sqrt(ox * ox + oy * oy) + @min(@max(qx, qy), 0.0) - rf;
                const edge_dist = @abs(dist + half_t) - half_t;
                if (edge_dist <= -0.5) {
                    self.blendPixel(x, y, color, 1.0);
                } else if (edge_dist < 0.5) {
                    self.blendPixel(x, y, color, 0.5 - edge_dist);
                }
            }
        }
    }

    pub fn fillCircle(self: *Canvas, cx: f32, cy: f32, radius: f32, color: u32) void {
        const x0: i32 = @max(0, @as(i32, @intFromFloat(@floor(cx - radius - 1.0))));
        const y0: i32 = @max(0, @as(i32, @intFromFloat(@floor(cy - radius - 1.0))));
        const x1: i32 = @min(@as(i32, @intCast(self.width)), @as(i32, @intFromFloat(@ceil(cx + radius + 1.0))));
        const y1: i32 = @min(@as(i32, @intCast(self.height)), @as(i32, @intFromFloat(@ceil(cy + radius + 1.0))));
        var y = y0;
        while (y < y1) : (y += 1) {
            const dy = (@as(f32, @floatFromInt(y)) + 0.5) - cy;
            var x = x0;
            while (x < x1) : (x += 1) {
                const dx = (@as(f32, @floatFromInt(x)) + 0.5) - cx;
                const d = @sqrt(dx * dx + dy * dy) - radius;
                if (d <= -0.5) {
                    self.blendPixel(x, y, color, 1.0);
                } else if (d < 0.5) {
                    self.blendPixel(x, y, color, 0.5 - d);
                }
            }
        }
    }

    pub fn drawCapsule(self: *Canvas, ax: f32, ay: f32, bx: f32, by: f32, radius: f32, color: u32) void {
        const min_x = @min(ax, bx) - radius - 1.0;
        const max_x = @max(ax, bx) + radius + 1.0;
        const min_y = @min(ay, by) - radius - 1.0;
        const max_y = @max(ay, by) + radius + 1.0;
        const x0: i32 = @max(0, @as(i32, @intFromFloat(@floor(min_x))));
        const y0: i32 = @max(0, @as(i32, @intFromFloat(@floor(min_y))));
        const x1: i32 = @min(@as(i32, @intCast(self.width)), @as(i32, @intFromFloat(@ceil(max_x))));
        const y1: i32 = @min(@as(i32, @intCast(self.height)), @as(i32, @intFromFloat(@ceil(max_y))));
        const vx = bx - ax;
        const vy = by - ay;
        const len_sq = vx * vx + vy * vy;

        var y = y0;
        while (y < y1) : (y += 1) {
            const py = @as(f32, @floatFromInt(y)) + 0.5;
            var x = x0;
            while (x < x1) : (x += 1) {
                const px = @as(f32, @floatFromInt(x)) + 0.5;
                var t: f32 = 0.0;
                if (len_sq > 0.0001) {
                    t = std.math.clamp(((px - ax) * vx + (py - ay) * vy) / len_sq, 0.0, 1.0);
                }
                const dx = px - (ax + vx * t);
                const dy = py - (ay + vy * t);
                const d = @sqrt(dx * dx + dy * dy) - radius;
                if (d <= -0.5) {
                    self.blendPixel(x, y, color, 1.0);
                } else if (d < 0.5) {
                    self.blendPixel(x, y, color, 0.5 - d);
                }
            }
        }
    }

    pub fn drawProgressRing(
        self: *Canvas,
        cx: f32,
        cy: f32,
        radius: f32,
        thickness: f32,
        progress: f32,
        track_color: u32,
        active_color: u32,
    ) void {
        const half_t = thickness * 0.5;
        const outer = radius + half_t + 2.0;
        const x0: i32 = @max(0, @as(i32, @intFromFloat(@floor(cx - outer))));
        const y0: i32 = @max(0, @as(i32, @intFromFloat(@floor(cy - outer))));
        const x1: i32 = @min(@as(i32, @intCast(self.width)), @as(i32, @intFromFloat(@ceil(cx + outer))));
        const y1: i32 = @min(@as(i32, @intCast(self.height)), @as(i32, @intFromFloat(@ceil(cy + outer))));
        const frac = std.math.clamp(progress, 0.0, 1.0);
        const sweep = frac * std.math.tau;

        var y = y0;
        while (y < y1) : (y += 1) {
            const dy = (@as(f32, @floatFromInt(y)) + 0.5) - cy;
            var x = x0;
            while (x < x1) : (x += 1) {
                const dx = (@as(f32, @floatFromInt(x)) + 0.5) - cx;
                const dist = @sqrt(dx * dx + dy * dy);
                const ring_d = @abs(dist - radius) - half_t;
                if (ring_d >= 0.5) continue;
                const cov = if (ring_d <= -0.5) 1.0 else (0.5 - ring_d);
                self.blendPixel(x, y, track_color, cov);
                if (sweep > 0.001) {
                    // Angle starting at 12 o'clock, increasing clockwise.
                    var ang = std.math.atan2(dx, -dy);
                    if (ang < 0.0) ang += std.math.tau;
                    if (ang <= sweep) {
                        self.blendPixel(x, y, active_color, cov);
                    }
                }
            }
        }
        // Rounded start & end caps for the active progress arc.
        if (sweep > 0.001) {
            self.fillCircle(cx, cy - radius, half_t, active_color);
            const end_x = cx + radius * @sin(sweep);
            const end_y = cy - radius * @cos(sweep);
            self.fillCircle(end_x, end_y, half_t, active_color);
        }
    }

    pub fn drawText(self: *Canvas, x_start: i32, y_start: i32, text: []const u8, scale: i32, color: u32) void {
        const s = @max(1, scale);
        var cx = x_start;
        for (text) |ch| {
            const rows = font.glyph5x7(ch);
            for (rows, 0..) |bits, row_idx| {
                var col: u3 = 0;
                while (col < 5) : (col += 1) {
                    const mask: u8 = @as(u8, 1) << (4 - col);
                    if ((bits & mask) != 0) {
                        self.fillRect(.{
                            .x = cx + @as(i32, col) * s,
                            .y = y_start + @as(i32, @intCast(row_idx)) * s,
                            .w = s,
                            .h = s,
                        }, color);
                    }
                }
            }
            cx += (font.GLYPH_W + 1) * s;
        }
    }

    pub fn drawTextCentered(self: *Canvas, rect: Rect, text: []const u8, scale: i32, color: u32) void {
        const tw = font.measureText(text, scale);
        const th = font.GLYPH_H * scale;
        const tx = rect.x + @divTrunc(rect.w - tw, 2);
        const ty = rect.y + @divTrunc(rect.h - th, 2);
        self.drawText(tx, ty, text, scale, color);
    }

    /// Draws large, smooth rounded-stroke vector digits (`MM:SS`) for the hero countdown.
    pub fn drawHeroClock(self: *Canvas, cx: f32, cy: f32, digit_h: f32, clock: []const u8, color: u32) void {
        const dw = digit_h * 0.56;
        const colon_w = digit_h * 0.28;
        const gap = digit_h * 0.16;
        const stroke = @max(3.0, digit_h * 0.085);

        var total_w: f32 = 0.0;
        for (clock, 0..) |ch, idx| {
            total_w += if (ch == ':') colon_w else dw;
            if (idx + 1 < clock.len) total_w += gap;
        }
        var x = cx - total_w * 0.5;
        const top = cy - digit_h * 0.5;
        const mid = cy;
        const bot = cy + digit_h * 0.5;

        for (clock) |ch| {
            if (ch == ':') {
                const mx = x + colon_w * 0.5;
                self.fillCircle(mx, cy - digit_h * 0.2, stroke * 1.1, color);
                self.fillCircle(mx, cy + digit_h * 0.2, stroke * 1.1, color);
                x += colon_w + gap;
                continue;
            }
            const x0 = x + stroke;
            const x1 = x + dw - stroke;
            const y0 = top + stroke;
            const y1 = mid;
            const y2 = bot - stroke;
            // 7-segment bitmask: top=1, tr=2, br=4, bot=8, bl=16, tl=32, mid=64
            const segs: u8 = switch (ch) {
                '0' => 1 | 2 | 4 | 8 | 16 | 32,
                '1' => 2 | 4,
                '2' => 1 | 2 | 64 | 16 | 8,
                '3' => 1 | 2 | 64 | 4 | 8,
                '4' => 32 | 64 | 2 | 4,
                '5' => 1 | 32 | 64 | 4 | 8,
                '6' => 1 | 32 | 64 | 16 | 4 | 8,
                '7' => 1 | 2 | 4,
                '8' => 1 | 2 | 4 | 8 | 16 | 32 | 64,
                '9' => 1 | 2 | 4 | 8 | 32 | 64,
                else => 64,
            };
            if ((segs & 1) != 0) self.drawCapsule(x0, y0, x1, y0, stroke, color);
            if ((segs & 2) != 0) self.drawCapsule(x1, y0, x1, y1, stroke, color);
            if ((segs & 4) != 0) self.drawCapsule(x1, y1, x1, y2, stroke, color);
            if ((segs & 8) != 0) self.drawCapsule(x0, y2, x1, y2, stroke, color);
            if ((segs & 16) != 0) self.drawCapsule(x0, y1, x0, y2, stroke, color);
            if ((segs & 32) != 0) self.drawCapsule(x0, y0, x0, y1, stroke, color);
            if ((segs & 64) != 0) self.drawCapsule(x0, y1, x1, y1, stroke, color);
            x += dw + gap;
        }
    }
};
