package com.smartremote.lan

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.*
import androidx.compose.ui.unit.*

internal val LightBlue = Color(0xFFEDF2FF)
internal val PageBlue = Brush.verticalGradient(listOf(Color(0xFFE7EFFF), Color(0xFFF4F7FC)), endY = 750f)

internal enum class AccountIcon(val path: String) {
    Person("M7 8A5 5 0 1 1 17 8A5 5 0 1 1 7 8M4 21A8 8 0 0 1 20 21"),
    Assist("M5 8A4 4 0 1 1 13 8A4 4 0 1 1 5 8M2 21A7 7 0 0 1 16 21M17 4Q24 8 17 12M18 15Q22 17 22 21"),
    Refresh("M3 11A9 9 0 0 1 18.5 6L21 9M21 4V9H16M21 13A9 9 0 0 1 5.5 18L3 15M3 20V15H8"),
    List("M3 5H3.5M3 12H3.5M3 19H3.5M8 5H21M8 12H21M8 19H21"),
    Grid("M3 3H10V10H3ZM14 3H21V10H14ZM3 14H10V21H3ZM14 14H21V21H14Z"),
    Back("M13 5L6 12L13 19M6 12H21"),
    Next("M9 6L15 12L9 18"),
    Security("M12 2Q8 5 4 5V11Q4 18 12 22Q20 18 20 11V5Q16 5 12 2ZM8.5 12L11 14.5L16 9.5"),
    Server("M5 3H19Q21 3 21 5V9Q21 11 19 11H5Q3 11 3 9V5Q3 3 5 3ZM5 13H19Q21 13 21 15V19Q21 21 19 21H5Q3 21 3 19V15Q3 13 5 13ZM7 7H7.5M7 17H7.5"),
}

@Composable
internal fun Mark(icon: AccountIcon, tint: Color = Ink, size: Dp = 22.dp) {
    val path = remember(icon) { PathParser().parsePathString(icon.path).toPath() }
    Canvas(Modifier.size(size)) {
        scale(this.size.width / 24f, pivot = Offset.Zero) {
            drawPath(path, tint, style = Stroke(1.8f, cap = StrokeCap.Round, join = StrokeJoin.Round))
        }
    }
}

@Composable
internal fun Paper(content: @Composable ColumnScope.() -> Unit) {
    Surface(Modifier.fillMaxWidth(), shape = RoundedCornerShape(20.dp), color = Color.White, shadowElevation = 2.dp) {
        Column(Modifier.padding(18.dp), verticalArrangement = Arrangement.spacedBy(12.dp), content = content)
    }
}

@Composable
internal fun Submit(title: String, enabled: Boolean, action: () -> Unit) {
    Button(onClick = action, enabled = enabled, shape = RoundedCornerShape(14.dp),
        modifier = Modifier.fillMaxWidth().heightIn(min = 50.dp),
        colors = ButtonDefaults.buttonColors(containerColor = Blue, contentColor = Color.White,
            disabledContainerColor = Color(0xFFA3B9FC), disabledContentColor = Color.White)) {
        Text(title, fontWeight = FontWeight.Bold, fontSize = 16.sp)
        Spacer(Modifier.width(10.dp))
        Glyph(Symbol.Arrow, Color.White, 18.dp)
    }
}

@Composable
internal fun SecretField(label: String, value: String, change: (String) -> Unit,
                         digits: Boolean = false, done: () -> Unit) {
    var show by remember { mutableStateOf(false) }
    LaunchedEffect(value.isEmpty()) { if (value.isEmpty()) show = false }
    OutlinedTextField(value, change, Modifier.fillMaxWidth(), singleLine = true,
        label = { Text(label) }, leadingIcon = { Glyph(Symbol.Key, Muted) },
        trailingIcon = {
            IconButton(onClick = { show = !show }, modifier = Modifier.semantics {
                contentDescription = if (show) "隐藏$label" else "显示$label"
            }) { Glyph(Symbol.Eye, if (show) Blue else Muted) }
        },
        visualTransformation = if (show) VisualTransformation.None else PasswordVisualTransformation(),
        shape = RoundedCornerShape(12.dp),
        keyboardOptions = KeyboardOptions(keyboardType = if (digits) KeyboardType.NumberPassword else KeyboardType.Password,
            autoCorrectEnabled = false, imeAction = ImeAction.Done),
        keyboardActions = KeyboardActions(onDone = { done() }))
}

@Composable
internal fun SecureHint(text: String) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.Center,
        verticalAlignment = Alignment.CenterVertically) {
        Mark(AccountIcon.Security, Color(0xFF5480DD), 16.dp)
        Spacer(Modifier.width(5.dp))
        Text(text, fontSize = 13.sp, color = Muted)
    }
}

internal fun groupedNumber(number: String) = number.chunked(3).joinToString(" ")

internal object NumberGroups : VisualTransformation, OffsetMapping {
    override fun originalToTransformed(offset: Int) = offset + (offset - 1).coerceAtLeast(0) / 3
    override fun transformedToOriginal(offset: Int) = offset - offset / 4
    override fun filter(text: AnnotatedString) = TransformedText(AnnotatedString(groupedNumber(text.text)), this)
}

internal fun assistanceProblem(number: String, ownNumber: String): String? = when {
    number.startsWith('0') -> "设备 ID 不能以 0 开头"
    !deviceNumber.matches(number) -> "请输入 9 位设备 ID"
    number == ownNumber -> "请输入对方的设备 ID"
    else -> null
}

private val userPattern = Regex("[a-zA-Z0-9_.-]{3,32}")

internal fun signInProblem(user: String, password: String, name: String): String? = when {
    !userPattern.matches(user.trim()) -> "账号为 3–32 位英文字母、数字、下划线、点或短横线"
    password.length !in 10..128 || password.isBlank() -> "密码需 10–128 个字符，不能全为空格"
    !validName(name.trim()) -> "本机名称限 1–48 位，不能含 < > & 或控制字符"
    else -> null
}
