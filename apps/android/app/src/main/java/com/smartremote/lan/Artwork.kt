package com.smartremote.lan

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.*
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

internal val Blue = Color(0xFF305CF3)
internal val Ink = Color(0xFF132444)
internal val Muted = Color(0xFF657591)
internal val Night = Color(0xFF10151F)
internal val Panel = Color(0xFF182131)
internal val Tile = Color(0xFF26334A)
internal val Silver = Color(0xFFB6C4DA)
internal val Green = Color(0xFF53E2A9)
internal val Red = Color(0xFFFF959E)

internal enum class Symbol(val data: String) {
    Update("M12 3V16M6 10L12 16L18 10M3 16V19Q3 21 5 21H19Q21 21 21 19V16"),
    Help("M2 12A10 10 0 1 1 22 12A10 10 0 1 1 2 12M9 9A3 3 0 1 1 15 10Q15 11 12 13M12 17H12.1"),
    Info("M2 12A10 10 0 1 1 22 12A10 10 0 1 1 2 12M12 11V16M12 7.5H12.1"),
    Feedback("M4 3H20Q22 3 22 5V16Q22 18 20 18H7L2 22V5Q2 3 4 3ZM7 7H16M7 10.5H17M7 14H13"),
    Tablet("M5 2H19Q21 2 21 4V20Q21 22 19 22H5Q3 22 3 20V4Q3 2 5 2ZM10 18H14"),
    Devices("M11 16H4Q2 16 2 14V5Q2 3 4 3H17Q19 3 19 5V7M9 16V20M6 20H11M16 10H20Q22 10 22 12V20Q22 22 20 22H16Q14 22 14 20V12Q14 10 16 10ZM18 19H18.1"),
    Pin("M12 17V22M9 7V11L5 14V17H19V14L15 11V7Q20 3 16 3H8Q4 3 9 7Z"),
    Edit("M3 21L4 16L17 3Q19 1 21 3Q23 5 21 7L8 20ZM15 5L19 9"),
    Remove("M3 6H21M9 6V3H15V6M5 6L6 21H18L19 6M10 10V17M14 10V17"),
    EyeOff("M2 2L22 22M3 9L2 12Q9 22 17 18M7 6Q16 2 22 12L20 15M9 10Q7 16 14 15"),
    Diagonal("M6 6H18V18M6 18L18 6"),
    PC("M4 3H20Q22 3 22 5V15Q22 17 20 17H4Q2 17 2 15V5Q2 3 4 3ZM12 17V21M8 21H16"),
    Key("M14 13A5.5 5.5 0 1 0 11 10L3 18V21H7V18H10V16ZM17 7H17.1"),
    Eye("M2 12Q12 -3 22 12Q12 27 2 12ZM9 12A3 3 0 1 1 15 12A3 3 0 1 1 9 12"),
    Arrow("M4 12H20M13 5L20 12L13 19"),
    Signal("M5 21V15M12 21V9M19 21V3"),
    Power("M12 2V12M6 6A9 9 0 1 0 18 6"),
    Touchpad("M4 4H20Q22 4 22 6V18Q22 20 20 20H4Q2 20 2 18V6Q2 4 4 4ZM2 14H22M12 14V20"),
    Hand("M7 14V4A2 2 0 0 1 11 4V11V9A2 2 0 0 1 15 9V11A2 2 0 0 1 19 11V12Q22 10 22 15Q22 22 15 22H12Q9 22 7 20L2 15Q1 12 4 12L7 14"),
    Keyboard("M4 4H20Q22 4 22 6V18Q22 20 20 20H4Q2 20 2 18V6Q2 4 4 4ZM6 8H6.1M10 8H10.1M14 8H14.1M18 8H18.1M8 12H8.1M12 12H12.1M16 12H16.1M8 16H16"),
    Command("M15 6V18A3 3 0 1 0 18 15H6A3 3 0 1 0 9 18V6A3 3 0 1 0 6 9H18A3 3 0 1 0 15 6"),
    Quality("M3 5H12M17 5H21M14 2V8M3 12H6M12 12H21M9 9V15M3 19H14M19 19H21M16 16V22"),
    More("M4 12H4.5M12 12H12.5M20 12H20.5"),
    Swap("M4 11H2V3H10V5M10 17H8V9H16V11M14 14H22V22H14Z"),
    Folder("M3 19V5Q3 3 5 3H10L13 6H19Q21 6 21 8V10H8L4 20H19L22 10H19"),
    Esc("M21 5V11Q21 15 17 15H4M9 10L4 15L9 20"),
    Settings("M10 2H14L15 5L18 6L20 5L22 9L20 11V13L22 15L20 19L18 18L15 19L14 22H10L9 19L6 18L4 19L2 15L4 13V11L2 9L4 5L6 6L9 5ZM9 12A3 3 0 1 1 15 12A3 3 0 1 1 9 12"),
    Copy("M4 16Q2 16 2 14V4Q2 2 4 2H14Q16 2 16 4M10 8H20Q22 8 22 10V20Q22 22 20 22H10Q8 22 8 20V10Q8 8 10 8"),
    Paste("M8 4H4V22H20V4H16M8 2H16V6H8Z"),
    Undo("M9 4L3 10L9 16M3 10H15A5 5 0 0 1 15 20H12"),
    Fit("M3 9V3H9M15 3H21V9M21 15V21H15M9 21H3V15M3 3L9 9M15 15L21 21M21 3L15 9M9 15L3 21"),
    Phone("M7 2H17Q19 2 19 4V20Q19 22 17 22H7Q5 22 5 20V4Q5 2 7 2ZM12 18H12.1"),
    Plus("M4 12H20M12 4V20"), Minus("M4 12H20"), Close("M5 5L19 19M5 19L19 5"),
    Mouse("M5 9A7 7 0 0 1 19 9V15A7 7 0 0 1 5 15ZM12 6V10"),
    Speaker("M3 9H7L13 4V20L7 15H3ZM16 9Q19 12 16 15M19 6Q25 12 19 18"),
    Cursor("M3 3L21 10L13 13L10 21Z"),
    Check("M4 13L9 18L20 6"),
}

private fun path(data: String) = PathParser().parsePathString(data).toPath()
private val outline = Stroke(1.8f, cap = StrokeCap.Round, join = StrokeJoin.Round)

@Composable
internal fun Glyph(symbol: Symbol, color: Color, size: Dp = 22.dp) {
    val path = remember(symbol) { path(symbol.data) }
    Canvas(Modifier.size(size)) {
        scale(this.size.width / 24f, pivot = Offset.Zero) { drawPath(path, color, style = outline) }
    }
}

@Composable
internal fun Brand() {
    val fill = Brush.linearGradient(listOf(Color(0xFF548BFF), Color(0xFF2344E6)))
    Canvas(Modifier.size(30.dp).background(fill, RoundedCornerShape(9.dp))) {
        scale(size.width / 48f, pivot = Offset.Zero) {
            val stroke = Stroke(4.2f, cap = StrokeCap.Round, join = StrokeJoin.Round)
            drawPath(path("M10 18.5H36L27 10"), Color.White, style = stroke)
            drawPath(path("M38 29.5H12L21 38"), Color(0xFFB5EFFF), style = stroke)
        }
    }
}

// Same phone, laptop and bidirectional mark as the connection illustration.
@Composable
internal fun ConnectionArt() {
    Canvas(Modifier.widthIn(max = 380.dp).fillMaxWidth().aspectRatio(348f / 190f)) {
        scale(size.width / 348, pivot = Offset.Zero) {
            val blue = Brush.linearGradient(listOf(Color(0xFFA0E4FF), Color(0xFF578CFF), Color(0xFF323CE8)),
                end = Offset(74f, 98f))
            val shade = Color(0xFF6497FF)
            val wave = Brush.linearGradient(listOf(Color(0xFF95F5FF), Color(0xFF429AFF), Color(0xFF373CE4)),
                start = Offset(8f, 32f), end = Offset(125f, 75f))
            val glow = Brush.radialGradient(listOf(Blue.copy(alpha = .26f), Blue.copy(alpha = 0f)),
                center = Offset(174f, 160f), radius = 150f)
            scale(1f, .14f, Offset(174f, 160f)) { drawCircle(glow, 150f, Offset(174f, 160f)) }
            drawPath(path("M85 138C2 120 -3 67 110 54S315 41 326 91C333 126 270 151 189 150M70 67C125 -10 282 0 297 89"),
                Color(0xFFA0BBFF), style = Stroke(1.6f, cap = StrokeCap.Round, pathEffect = PathEffect.dashPathEffect(floatArrayOf(3f, 6f))))
            drawPath(path("M78 16Q79 27 90 28Q79 29 78 40Q77 29 66 28Q77 27 78 16M302 124Q303 133 312 134Q303 135 302 144Q301 135 292 134Q301 133 302 124"),
                Brush.linearGradient(listOf(Color(0xFFB9E5FF), Color(0xFF8B98FF)), end = Offset(310f, 140f)))
            drawCircle(shade, 4f, Offset(22f, 87f))
            drawCircle(shade, 6f, Offset(284f, 30f))
            rotate(-4f, Offset(212f, 86f)) {
                translate(144f, 27f) {
                    drawRoundRect(shade, Offset(4f, 2f), Size(142f, 100f), CornerRadius(10f))
                    drawRoundRect(Color.White, size = Size(142f, 99f), cornerRadius = CornerRadius(10f))
                    drawRoundRect(blue, Offset(5f, 5f), Size(132f, 88f), CornerRadius(7f))
                    drawPath(path("M5 48C56 6 61 78 137 11V86Q137 93 130 93H12Q5 93 5 86Z"), wave)
                    drawPath(path("M5 73C43 15 92 98 137 31V87Q137 93 131 93H11Q5 93 5 87Z"), blue)
                    drawPath(path("M5 82C56 28 79 113 137 48V87Q137 93 131 93H11Q5 93 5 87Z"), wave)
                    drawPath(path("M5 99H146V105L109 128H-42V122Z"), shade)
                    drawPath(path("M2 99H146L105 122H-42Z"), Color.White)
                    drawPath(path("M5 102H126L105 113H-16ZM28 115H59L50 120H19Z"), shade)
                    drawPath(path("M0 106H121M-10 110H114M15 102L-7 114M31 102L9 114M47 102L25 114M63 102L41 114M79 102L57 114M95 102L73 114M111 102L89 114"), Color(0xFFD4E6FF), style = Stroke(1f))
                }
            }
            rotate(-8f, Offset(89f, 100f)) {
                translate(56f, 49f) {
                    drawRoundRect(shade, Offset(-3f, 1f), Size(53f, 103f), CornerRadius(11f))
                    drawRoundRect(Color.White, size = Size(53f, 103f), cornerRadius = CornerRadius(11f))
                    drawRoundRect(blue, Offset(3f, 3f), Size(47f, 97f), CornerRadius(9f))
                    drawPath(path("M3 66Q28 65 50 36V92Q50 100 42 100H11Q3 100 3 92Z"), wave)
                    drawPath(path("M3 84Q31 84 50 57V92Q50 100 42 100H11Q3 100 3 92Z"), blue)
                    drawLine(Blue, Offset(18f, 9f), Offset(34f, 9f), 3f, StrokeCap.Round)
                    drawLine(Color.White, Offset(18f, 95f), Offset(34f, 95f), 2f, StrokeCap.Round)
                }
                translate(112f, 66f) {
                    drawRoundRect(Blue.copy(alpha = .13f), Offset(0f, 4f), Size(54f, 54f), CornerRadius(17f))
                    drawRoundRect(Color.White, size = Size(54f, 54f), cornerRadius = CornerRadius(17f))
                    drawPath(path("M13 21H39L30 13M41 33H15L24 41"), Blue,
                        style = Stroke(4.5f, cap = StrokeCap.Round, join = StrokeJoin.Round))
                }
            }
        }
    }
}
