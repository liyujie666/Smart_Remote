package com.smartremote.lan

// SR/2 CursorShape. (0, 0) is always the input hot spot. The I-beam and
// resize cursors are centered there, the arrow and hand point at it.
enum class RemoteCursor(internal val id: Int, internal val path: String, internal val filled: Boolean = false) {
    Arrow(0, "M0 0L24 16L14 18L19 28L14 31L8 20L0 27Z", true),
    Text(1, "M-5 -12H5M0 -12V12M-5 12H5"),
    Hand(2, "M-2 15V2Q0 -2 3 2V11Q6 8 9 12Q12 10 15 14Q20 12 20 18V21L17 30H0L-10 18Q-10 12 -5 15L-2 18Z", true),
    Cross(3, "M-13 0H13M0 -13V13"),
    Move(4, "M-14 0H14M0 -14V14M-10 -4L-14 0L-10 4M10 -4L14 0L10 4M-4 -10L0 -14L4 -10M-4 10L0 14L4 10"),
    Horizontal(5, "M-14 0H14M-9 -5L-14 0L-9 5M9 -5L14 0L9 5"),
    Vertical(6, "M0 -14V14M-5 -9L0 -14L5 -9M-5 9L0 14L5 9"),
    NWSE(7, "M-10 -10L10 10M-10 -3V-10H-3M3 10H10V3"),
    NESW(8, "M-10 10L10 -10M-10 3V10H-3M3 -10H10V-3"),
    Forbidden(9, "M-12 0A12 12 0 1 0 12 0A12 12 0 1 0 -12 0M-8 -8L8 8"),
    Wait(10, "M-9 -12H9M-9 12H9M-7 -12V-8L7 8V12M7 -12V-8L-7 8V12");

    companion object {
        internal fun fromWire(value: Int) = entries.firstOrNull { it.id == value } ?: Arrow
    }
}
