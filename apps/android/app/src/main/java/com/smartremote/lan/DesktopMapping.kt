package com.smartremote.lan

import kotlin.math.roundToInt

// Coordinates are fractions of the fitted image, excluding the letterbox and
// toolbars. Keep fractional motion until the final conversion to SR/2.
internal data class Point(val x: Float = .5f, val y: Float = .5f) {
    fun moved(dx: Float, dy: Float) = Point((x + dx).coerceIn(0f, 1f), (y + dy).coerceIn(0f, 1f))
    val wireX get() = (65535 * x).roundToInt()
    val wireY get() = (65535 * y).roundToInt()
}

internal data class Viewport(val scale: Float = 1f, val left: Float = 0f, val top: Float = 0f) {
    fun desktop(x: Float, y: Float): Point? {
        if (x !in 0f..1f || y !in 0f..1f) return null
        return Point(((x - left) / scale).coerceIn(0f, 1f), ((y - top) / scale).coerceIn(0f, 1f))
    }

    fun screen(p: Point) = Point(left + p.x * scale, top + p.y * scale)

    // Shift the displayed image only. Pointer movement stays relative to the
    // full image, and closing the keyboard restores the previous zoom/pan.
    fun aboveKeyboard(cursor: Point, visibleHeight: Float): Viewport {
        if (visibleHeight >= 1f) return this
        val height = visibleHeight.coerceAtLeast(0f)
        val offset = (height * .5f - cursor.y * scale).coerceIn(height - scale, 0f)
        return copy(top = offset)
    }

    fun adjust(zoom: Float, pivot: Point = Point(), dx: Float = 0f, dy: Float = 0f): Viewport {
        val next = zoom.coerceIn(1f, 3f)
        fun shift(edge: Float, focus: Float, delta: Float) =
            (focus + (edge - focus) * next / scale + delta).coerceIn(1f - next, 0f)
        return Viewport(next, shift(left, pivot.x, dx), shift(top, pivot.y, dy))
    }

    fun reveal(cursor: Point): Viewport {
        fun bound(edge: Float, position: Float): Float {
            val offset = position * scale
            return edge.coerceIn(-offset, 1f - offset)
        }
        return copy(left = bound(left, cursor.x), top = bound(top, cursor.y))
    }
}

internal const val Shift = 0x10
internal const val Ctrl = 0x11
internal const val Alt = 0x12
internal const val Win = 0x5b
