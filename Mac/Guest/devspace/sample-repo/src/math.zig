const std = @import("std");

pub fn add(a: i64, b: i64) i64 {
    return a + b;
}

pub fn multiply(a: i64, b: i64) i64 {
    return a * b;
}

pub fn clamp(value: i64, low: i64, high: i64) i64 {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

test "add combines signed integers" {
    try std.testing.expectEqual(@as(i64, 7), add(3, 4));
    try std.testing.expectEqual(@as(i64, -1), add(2, -3));
}

test "multiply scales integers" {
    try std.testing.expectEqual(@as(i64, 42), multiply(6, 7));
    try std.testing.expectEqual(@as(i64, 0), multiply(0, 99));
}

test "clamp keeps values within bounds" {
    try std.testing.expectEqual(@as(i64, 10), clamp(5, 10, 20));
    try std.testing.expectEqual(@as(i64, 15), clamp(15, 10, 20));
    try std.testing.expectEqual(@as(i64, 20), clamp(25, 10, 20));
}
