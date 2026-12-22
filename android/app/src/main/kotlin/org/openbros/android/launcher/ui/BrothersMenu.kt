package org.openbros.android.launcher.ui

import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.interaction.collectIsHoveredAsState
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.BiasAlignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.roundToInt

// Building blocks that look like Battle Brothers' own main menu and dialogs.

private val TextShadow = Shadow(Color.Black, Offset(2f, 2f), 3f)
private val CardShape = RoundedCornerShape(2.dp)

/** Heights of the title plank, the iron strip and the bottom plank of a dialog. */
private val PlankHeight = 48.dp
private val StripHeight = 26.dp
private val FooterHeight = 60.dp

/** Full-screen painting that drifts very slowly. [dim] (0..1) darkens it behind a dialog. */
@Composable
fun MenuBackground(dim: Float) {
    val art = LocalGameMenuArt.current
    val drift = rememberInfiniteTransition(label = "drift").animateFloat(
        initialValue = 1.01f,
        targetValue = 1.07f,
        animationSpec = infiniteRepeatable(tween(40_000, easing = LinearEasing), RepeatMode.Reverse),
        label = "driftScale"
    )
    val shade by animateFloatAsState(dim, tween(300), label = "shade")
    Box(
        Modifier
            .fillMaxSize()
            .clipToBounds()
            .background(Brush.verticalGradient(listOf(Color(0xFF2B1D13), Color(0xFF120C08), Color.Black)))
    ) {
        Crossfade(art.background, animationSpec = tween(700), label = "background") { picture ->
            if (picture != null) {
                Image(
                    bitmap = picture,
                    contentDescription = null,
                    contentScale = ContentScale.Crop,
                    alignment = BiasAlignment(0f, -0.3f),
                    modifier = Modifier
                        .fillMaxSize()
                        .graphicsLayer {
                            scaleX = drift.value
                            scaleY = drift.value
                        }
                )
            }
        }
        Box(Modifier.fillMaxSize().drawBehind { drawRect(Color.Black, alpha = shade) })
    }
}

/** The hanging red cloth the menu buttons sit on. */
fun Modifier.menuBanner(art: GameMenuArt): Modifier = drawBehind {
    val cloth = art.banner
    if (cloth != null) {
        drawImage(cloth, dstSize = size.toIntSize())
        return@drawBehind
    }
    val w = size.width
    val h = size.height
    val edge = Path().apply {
        moveTo(w * 0.04f, h * 0.02f)
        lineTo(w * 0.96f, h * 0.02f)
        lineTo(w * 0.96f, h * 0.93f)
        val teeth = 8
        for (i in 0..teeth) {
            val x = w * (0.96f - 0.92f * i / teeth)
            lineTo(x, h * if (i % 2 == 0) 0.93f else 0.985f)
        }
        close()
    }
    drawPath(edge, Brush.verticalGradient(listOf(Color(0xFF6B1826), Color(0xFF3E0E17))))
    drawPath(edge, Color(0xFF7A5A24), style = Stroke(2.dp.toPx()))
    drawRect(Color(0xFF1B120C), size = Size(w, h * 0.022f))
}

@Composable
fun MenuLogo(modifier: Modifier = Modifier) {
    val art = LocalGameMenuArt.current
    val colors = LocalObsColors.current
    val logo = art.logo
    if (logo != null) {
        Image(logo, contentDescription = "Battle Brothers", contentScale = ContentScale.Fit, modifier = modifier)
    } else {
        Box(modifier, contentAlignment = Alignment.Center) {
            Text(
                "OPENBROS",
                color = colors.accent,
                fontFamily = art.titleFont,
                fontSize = 32.sp,
                maxLines = 1,
                softWrap = false,
                style = TextStyle(shadow = TextShadow)
            )
        }
    }
}

/** Wide main menu button. */
@Composable
fun MenuButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, fontSize: TextUnit = 18.sp) {
    SkinnedButton(LocalGameMenuArt.current.menuButton, onClick, modifier, selected = false, enabled = true) {
        ButtonLabel(text, fontSize)
    }
}

/** Small dialog button; [selected] keeps it lit. */
@Composable
fun SmallButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    selected: Boolean = false,
    enabled: Boolean = true
) {
    SkinnedButton(
        LocalGameMenuArt.current.smallButton,
        onClick,
        modifier.defaultMinSize(minWidth = 96.dp, minHeight = 46.dp),
        selected,
        enabled
    ) {
        ButtonLabel(text, 14.sp, Modifier.padding(horizontal = 18.dp, vertical = 10.dp))
    }
}

@Composable
private fun ButtonLabel(text: String, fontSize: TextUnit, modifier: Modifier = Modifier) {
    Text(
        text,
        modifier = modifier,
        color = LocalObsColors.current.accent,
        fontFamily = LocalGameMenuArt.current.titleFont,
        fontSize = fontSize,
        maxLines = 1,
        overflow = TextOverflow.Ellipsis,
        textAlign = TextAlign.Center,
        style = TextStyle(shadow = TextShadow)
    )
}

@Composable
private fun SkinnedButton(
    art: ButtonArt,
    onClick: () -> Unit,
    modifier: Modifier,
    selected: Boolean,
    enabled: Boolean,
    content: @Composable () -> Unit
) {
    val source = remember { MutableInteractionSource() }
    val pressed by source.collectIsPressedAsState()
    val hovered by source.collectIsHoveredAsState()
    val focused by source.collectIsFocusedAsState()
    val light = animateFloatAsState(
        if (enabled && (pressed || hovered || focused || selected)) 1f else 0f, tween(160), label = "light"
    )
    val press = animateFloatAsState(if (pressed) 0.97f else 1f, tween(110), label = "press")
    Box(
        modifier = modifier
            .graphicsLayer {
                scaleX = press.value
                scaleY = press.value
                alpha = if (enabled) 1f else 0.5f
            }
            .drawBehind {
                drawButton(art.normal, Color(0xFF3A2217), 1f)
                if (light.value > 0f) drawButton(art.lit, Color(0xFF813218), light.value)
            }
            .clickable(
                interactionSource = source,
                indication = null,
                enabled = enabled,
                role = Role.Button,
                onClick = onClick
            ),
        contentAlignment = Alignment.Center
    ) { content() }
}

/** Ends keep their shape, the middle stretches. */
private fun DrawScope.drawButton(picture: ImageBitmap?, plain: Color, alpha: Float) {
    if (picture == null) {
        val inset = 3.dp.toPx()
        val area = Size(size.width - 2 * inset, size.height - 2 * inset)
        drawRect(plain, Offset(inset, inset), area, alpha)
        drawRect(Color(0xFF9A6B22), Offset(inset, inset), area, alpha, Stroke(1.dp.toPx()))
        return
    }
    val h = size.height.roundToInt()
    val w = size.width.roundToInt()
    val srcCap = minOf(20, picture.width / 3)
    val cap = minOf((srcCap * size.height / picture.height).roundToInt(), w / 2)
    fun part(srcX: Int, srcW: Int, x: Int, width: Int) = drawImage(
        picture,
        srcOffset = IntOffset(srcX, 0),
        srcSize = IntSize(srcW, picture.height),
        dstOffset = IntOffset(x, 0),
        dstSize = IntSize(width, h),
        alpha = alpha
    )
    part(0, srcCap, 0, cap)
    part(srcCap, picture.width - 2 * srcCap, cap, w - 2 * cap)
    part(picture.width - srcCap, srcCap, w - cap, cap)
}

/** Wooden dialog with a title plank, an iron strip for [subtitle] and a bottom plank for [footer]. */
@Composable
fun MenuDialog(
    title: String,
    subtitle: String,
    modifier: Modifier = Modifier,
    footer: @Composable () -> Unit,
    content: @Composable ColumnScope.() -> Unit
) {
    val art = LocalGameMenuArt.current
    val colors = LocalObsColors.current
    Column(modifier.drawBehind { drawDialog(art.dialog) }) {
        Box(Modifier.fillMaxWidth().height(PlankHeight), contentAlignment = Alignment.Center) {
            Text(
                title,
                color = colors.accent,
                fontFamily = art.titleFont,
                fontSize = 22.sp,
                maxLines = 1,
                style = TextStyle(shadow = TextShadow)
            )
        }
        Box(
            Modifier.fillMaxWidth().height(StripHeight).padding(horizontal = 16.dp),
            contentAlignment = Alignment.Center
        ) {
            Text(
                subtitle,
                color = colors.textPrimary,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                style = MaterialTheme.typography.bodySmall.copy(shadow = TextShadow)
            )
        }
        Column(Modifier.weight(1f).fillMaxWidth().padding(horizontal = 16.dp), content = content)
        Box(Modifier.fillMaxWidth().height(FooterHeight), contentAlignment = Alignment.Center) { footer() }
    }
}

private fun DrawScope.drawDialog(picture: ImageBitmap?) {
    val plank = PlankHeight.toPx().roundToInt()
    val strip = StripHeight.toPx().roundToInt()
    val foot = FooterHeight.toPx().roundToInt()
    val w = size.width.roundToInt()
    val h = size.height.roundToInt()
    if (picture == null) {
        drawRect(Brush.verticalGradient(listOf(Color(0xFF2E2116), Color(0xFF1D140D))))
        drawRect(Color(0xFF39323A), Offset(0f, plank.toFloat()), Size(size.width, strip.toFloat()))
        drawRect(Color(0xFF241910), Offset(0f, (h - foot).toFloat()), Size(size.width, foot.toFloat()))
        drawRect(Color(0xFF6A4E24), style = Stroke(1.dp.toPx()))
        return
    }
    // Rows of the 1024x768 picture where the strip, the boards and the bottom plank start.
    fun row(y: Int) = y * picture.height / 768
    fun part(from: Int, to: Int, y: Int, height: Int) {
        if (height <= 0) return
        drawImage(
            picture,
            srcOffset = IntOffset(0, row(from)),
            srcSize = IntSize(picture.width, row(to) - row(from)),
            dstOffset = IntOffset(0, y),
            dstSize = IntSize(w, height)
        )
    }
    part(0, 78, 0, plank)
    part(78, 122, plank, strip)
    part(122, 706, plank + strip, h - plank - strip - foot)
    part(706, 768, h - foot, foot)
}

/** Translucent dark box, as the game uses for text over a picture. */
@Composable
fun MenuCard(modifier: Modifier = Modifier, content: @Composable ColumnScope.() -> Unit) {
    Column(
        modifier
            .clip(CardShape)
            .background(LocalObsColors.current.surface)
            .border(1.dp, LocalObsColors.current.border, CardShape)
            .padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
        content = content
    )
}

/** Label with a switch; the whole row reacts. */
@Composable
fun SwitchRow(
    label: String,
    checked: Boolean,
    onChange: (Boolean) -> Unit,
    detail: String = "",
    enabled: Boolean = true
) {
    val colors = LocalObsColors.current
    Row(
        Modifier
            .fillMaxWidth()
            .obsFocusRing(CardShape)
            .toggleable(value = checked, enabled = enabled, role = Role.Switch, onValueChange = onChange)
            .padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(Modifier.weight(1f).padding(end = 12.dp)) {
            Text(label, color = colors.textPrimary)
            if (detail.isNotEmpty()) {
                Text(detail, color = colors.textSecondary, style = MaterialTheme.typography.bodySmall)
            }
        }
        Switch(
            checked = checked,
            onCheckedChange = null,
            enabled = enabled,
            colors = SwitchDefaults.colors(
                checkedThumbColor = colors.accent,
                checkedTrackColor = Color(0xFF813218),
                checkedBorderColor = colors.accentDim,
                uncheckedThumbColor = colors.textSecondary,
                uncheckedTrackColor = Color(0xFF1A120C),
                uncheckedBorderColor = colors.border
            )
        )
    }
}

/** 0 to 1 once, when the menu first appears; [part] gives each row its own short, delayed share. */
class MenuIntro(private val progress: () -> Float) {
    fun part(index: Int): Float = (progress() * 1.7f - index * 0.1f).coerceIn(0f, 1f)
}

@Composable
fun rememberMenuIntro(shown: Boolean): MenuIntro {
    val progress = animateFloatAsState(
        if (shown) 1f else 0f, tween(650, easing = FastOutSlowInEasing), label = "intro"
    )
    return remember(progress) { MenuIntro { progress.value } }
}

/** Fades in while settling down by [distance]. */
fun Modifier.introDrop(intro: MenuIntro, index: Int, distance: Dp): Modifier = graphicsLayer {
    val p = intro.part(index)
    alpha = p
    translationY = -(1f - p) * distance.toPx()
}

private fun Size.toIntSize() = IntSize(width.roundToInt(), height.roundToInt())
