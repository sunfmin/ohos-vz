const std = @import("std");

const PNG_SIG = [8]u8{ 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };

fn crc32(data: []const u8) u32 {
    var crc: u32 = 0xffffffff;
    for (data) |b| {
        crc ^= b;
        var bit: u4 = 0;
        while (bit < 8) : (bit += 1) {
            if ((crc & 1) != 0) {
                crc = (crc >> 1) ^ 0xedb88320;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

fn adler32Update(s1_ptr: *u32, s2_ptr: *u32, data: []const u8) void {
    var s1 = s1_ptr.*;
    var s2 = s2_ptr.*;
    for (data) |b| {
        s1 = (s1 + b) % 65521;
        s2 = (s2 + s1) % 65521;
    }
    s1_ptr.* = s1;
    s2_ptr.* = s2;
}

fn appendBe32(out: *std.ArrayList(u8), alloc: std.mem.Allocator, val: u32) !void {
    const bytes = [4]u8{
        @intCast((val >> 24) & 0xff),
        @intCast((val >> 16) & 0xff),
        @intCast((val >> 8) & 0xff),
        @intCast(val & 0xff),
    };
    try out.appendSlice(alloc, &bytes);
}

fn appendChunk(out: *std.ArrayList(u8), alloc: std.mem.Allocator, tag: [4]u8, payload: []const u8) !void {
    try appendBe32(out, alloc, @intCast(payload.len));
    const crc_start = out.items.len;
    try out.appendSlice(alloc, &tag);
    try out.appendSlice(alloc, payload);
    const sum = crc32(out.items[crc_start..]);
    try appendBe32(out, alloc, sum);
}

/// Encodes an RGBA8888 pixel buffer (`u32` little-endian `0xAABBGGRR`, matching
/// OpenHarmony `NATIVEBUFFER_PIXEL_FMT_RGBA_8888` and `rfb.h`) into a standard
/// lossless PNG image using zlib stored blocks (zero external dependencies).
pub fn encodeRgba(alloc: std.mem.Allocator, width: u32, height: u32, pixels: []const u32) ![]u8 {
    if (width == 0 or height == 0 or pixels.len < @as(usize, width) * @as(usize, height)) {
        return error.InvalidDimensions;
    }
    const row_bytes: usize = 1 + @as(usize, width) * 4;
    const raw_total: usize = row_bytes * @as(usize, height);

    var raw = try alloc.alloc(u8, raw_total);
    defer alloc.free(raw);

    for (0..height) |y| {
        const dst_off = y * row_bytes;
        raw[dst_off] = 0; // PNG filter type 0 (None)
        const src_row = pixels[y * width .. (y + 1) * width];
        for (src_row, 0..) |px, x| {
            const p = dst_off + 1 + x * 4;
            raw[p + 0] = @intCast(px & 0xff); // R
            raw[p + 1] = @intCast((px >> 8) & 0xff); // G
            raw[p + 2] = @intCast((px >> 16) & 0xff); // B
            raw[p + 3] = @intCast((px >> 24) & 0xff); // A
        }
    }

    var zlib_buf = std.ArrayList(u8).empty;
    defer zlib_buf.deinit(alloc);
    try zlib_buf.ensureTotalCapacity(alloc, raw.len + (raw.len / 65535 + 2) * 5 + 16);

    // zlib header: CMF=0x78 (deflate, 32K window), FLG=0x01 (no dict, FCHECK valid).
    try zlib_buf.appendSlice(alloc, &[_]u8{ 0x78, 0x01 });

    var s1: u32 = 1;
    var s2: u32 = 0;
    adler32Update(&s1, &s2, raw);

    var off: usize = 0;
    while (off < raw.len) {
        const chunk_len: usize = @min(65535, raw.len - off);
        const is_final: u8 = if (off + chunk_len >= raw.len) 1 else 0;
        const len16: u16 = @intCast(chunk_len);
        const nlen16: u16 = ~len16;
        try zlib_buf.appendSlice(alloc, &[_]u8{
            is_final,
            @intCast(len16 & 0xff),
            @intCast((len16 >> 8) & 0xff),
            @intCast(nlen16 & 0xff),
            @intCast((nlen16 >> 8) & 0xff),
        });
        try zlib_buf.appendSlice(alloc, raw[off .. off + chunk_len]);
        off += chunk_len;
    }
    try appendBe32(&zlib_buf, alloc, (s2 << 16) | s1);

    var out = std.ArrayList(u8).empty;
    errdefer out.deinit(alloc);
    try out.ensureTotalCapacity(alloc, zlib_buf.items.len + 64);
    try out.appendSlice(alloc, &PNG_SIG);

    var ihdr: [13]u8 = undefined;
    ihdr[0] = @intCast((width >> 24) & 0xff);
    ihdr[1] = @intCast((width >> 16) & 0xff);
    ihdr[2] = @intCast((width >> 8) & 0xff);
    ihdr[3] = @intCast(width & 0xff);
    ihdr[4] = @intCast((height >> 24) & 0xff);
    ihdr[5] = @intCast((height >> 16) & 0xff);
    ihdr[6] = @intCast((height >> 8) & 0xff);
    ihdr[7] = @intCast(height & 0xff);
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // color type: RGBA
    ihdr[10] = 0; // compression
    ihdr[11] = 0; // filter
    ihdr[12] = 0; // interlace
    try appendChunk(&out, alloc, .{ 'I', 'H', 'D', 'R' }, &ihdr);
    try appendChunk(&out, alloc, .{ 'I', 'D', 'A', 'T' }, zlib_buf.items);
    try appendChunk(&out, alloc, .{ 'I', 'E', 'N', 'D' }, &.{});

    return out.toOwnedSlice(alloc);
}

test "encodeRgba emits valid PNG header and IEND" {
    const alloc = std.testing.allocator;
    const pixels = [_]u32{ 0xff112233, 0xff445566, 0xff778899, 0xffaabbcc };
    const png = try encodeRgba(alloc, 2, 2, &pixels);
    defer alloc.free(png);

    try std.testing.expectEqualSlices(u8, &PNG_SIG, png[0..8]);
    try std.testing.expectEqualStrings("IHDR", png[12..16]);
    try std.testing.expectEqualStrings("IEND", png[png.len - 8 .. png.len - 4]);
}
