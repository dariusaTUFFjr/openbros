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
import androidx.annotation.DrawableRes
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
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.requiredSize
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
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
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.layout.AlignmentLine
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.layout.FirstBaseline
import androidx.compose.ui.layout.layout
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.openbros.android.R
import kotlin.math.roundToInt

// Building blocks that look like Battle Brothers' own main menu and dialogs.

val TextShadow = Shadow(Color.Black, Offset(2f, 2f), 3f)
private val CardShape = RoundedCornerShape(2.dp)

/** Heights of the title plank, the iron strip and the bottom plank of a dialog. */
private val PlankHeight = 44.dp
private val StripHeight = 26.dp
private val FooterHeight = 54.dp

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
            .background(Color.Black)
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
    art.banner?.let { drawImage(it, dstSize = size.toIntSize()) }
}

private val LetterMetal = Brush.verticalGradient(
    0f to Color(0xFFFFF6DF), 0.45f to Color(0xFFD9BE8C), 0.55f to Color(0xFF9C7A45), 1f to Color(0xFFE2C793)
)

/** The app icon's shield with the OpenBros name in raised letters below it. */
@Composable
fun OpenBrosLogo(modifier: Modifier = Modifier) {
    BoxWithConstraints(modifier, contentAlignment = Alignment.Center) {
        val nameWidth = minOf(maxWidth * 0.85f, maxHeight * 1.7f, 340.dp)
        // "OPENBROS" measures about 5.9 em in the game's title font.
        val letters = with(LocalDensity.current) { (nameWidth / 5.9f).toSp() }
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            val shield = nameWidth * 0.32f
            Box(Modifier.size(shield), contentAlignment = Alignment.Center) {
                // The shield is 62 of the picture's 108 units wide.
                Image(
                    painterResource(R.drawable.ic_launcher_foreground),
                    contentDescription = null,
                    modifier = Modifier.requiredSize(shield * (108f / 62f))
                )
            }
            Box {
                // A shadow on the gradient text itself would take the gradient's colours.
                LogoName(letters, TextStyle(color = Color.Black, shadow = Shadow(Color.Black, Offset(0f, 5f), 12f)))
                LogoName(letters, TextStyle(brush = LetterMetal))
            }
        }
    }
}

@Composable
private fun LogoName(size: TextUnit, style: TextStyle) {
    Text(
        "OPENBROS",
        fontFamily = LocalGameMenuArt.current.titleFont,
        fontWeight = FontWeight.Bold,
        fontSize = size,
        maxLines = 1,
        softWrap = false,
        overflow = TextOverflow.Visible,
        style = style
    )
}

/**
 * Centres one line of text by its capital letters. The game's fonts have more room below the letters than
 * above, so centring the whole line would leave the letters too high.
 */
fun Modifier.centerCapitals(fontSize: TextUnit): Modifier = layout { measurable, constraints ->
    val line = measurable.measure(constraints)
    val baseline = line[FirstBaseline]
    val capitals = fontSize.toPx() * 0.7f
    val shift = if (baseline == AlignmentLine.Unspecified) 0f else line.height / 2f - (baseline - capitals / 2f)
    layout(line.width, line.height) { line.place(0, shift.roundToInt()) }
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

/** A small button with a one-colour picture; [label] is what a screen reader says. */
@Composable
fun SmallIconButton(@DrawableRes icon: Int, label: String, onClick: () -> Unit, modifier: Modifier = Modifier) {
    SkinnedButton(
        LocalGameMenuArt.current.smallButton,
        onClick,
        modifier.defaultMinSize(minWidth = 64.dp, minHeight = 46.dp),
        selected = false,
        enabled = true
    ) {
        Image(
            painterResource(icon),
            contentDescription = label,
            modifier = Modifier.size(24.dp),
            colorFilter = ColorFilter.tint(LocalObsColors.current.accent)
        )
    }
}

@Composable
private fun ButtonLabel(text: String, fontSize: TextUnit, modifier: Modifier = Modifier) {
    Text(
        text,
        modifier = modifier.centerCapitals(fontSize),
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
        contentAlignment = remember(art) {
            // The visible button is not in the middle of its picture, because of the painted shadow.
            Alignment { size, space, direction ->
                Alignment.Center.align(size, space, direction) + IntOffset(0, (art.centerShift * space.height).roundToInt())
            }
        }
    ) { content() }
}

/** Ends keep their shape, the middle stretches. */
internal fun DrawScope.drawButton(picture: ImageBitmap?, plain: Color, alpha: Float) {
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
                modifier = Modifier.centerCapitals(22.sp),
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
                modifier = Modifier.centerCapitals(MaterialTheme.typography.bodySmall.fontSize),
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
    if (picture == null) return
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

/** Only the boards of the dialog, as large as asked for. */
internal fun DrawScope.drawBoards(picture: ImageBitmap?) {
    if (picture == null) return drawRect(Color(0xFF1D130B))
    val top = 122 * picture.height / 768
    drawImage(
        picture,
        srcOffset = IntOffset(0, top),
        srcSize = IntSize(picture.width, 706 * picture.height / 768 - top),
        dstSize = IntSize(size.width.roundToInt(), size.height.roundToInt())
    )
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

/** Label, value and a gold handle on a dark rail. Left and right move it with a controller or a keyboard. */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun MenuSlider(
    label: String,
    shown: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    onChange: (Float) -> Unit,
    onDone: (() -> Unit)? = null
) {
    val colors = LocalObsColors.current
    val source = remember { MutableInteractionSource() }
    val focused by source.collectIsFocusedAsState()
    Column(Modifier.fillMaxWidth()) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            Text(label, color = colors.textPrimary)
            Text(shown, color = colors.accent)
        }
        Slider(
            value = value,
            onValueChange = onChange,
            onValueChangeFinished = onDone,
            valueRange = range,
            interactionSource = source,
            modifier = Modifier.height(36.dp).onPreviewKeyEvent { event ->
                val way = when (event.key) {
                    Key.DirectionLeft -> -1
                    Key.DirectionRight -> 1
                    else -> return@onPreviewKeyEvent false
                }
                if (event.type == KeyEventType.KeyDown) {
                    val step = (range.endInclusive - range.start) / 20f
                    onChange((value + way * step).coerceIn(range))
                } else {
                    onDone?.invoke()
                }
                true
            },
            thumb = {
                Box(
                    Modifier
                        .size(width = 16.dp, height = 26.dp)
                        .clip(CardShape)
                        .background(HandleMetal)
                        .border(if (focused) 2.dp else 1.dp, if (focused) Color(0xFFFFF6DF) else Color(0xFF3A2410), CardShape)
                )
            },
            track = {
                val part = ((value - range.start) / (range.endInclusive - range.start)).coerceIn(0f, 1f)
                Box(
                    Modifier
                        .fillMaxWidth()
                        .height(8.dp)
                        .clip(CardShape)
                        .background(Color(0xFF120C08))
                        .drawBehind { drawRect(Color(0xFF813218), size = Size(size.width * part, size.height)) }
                        .border(1.dp, colors.accentDim, CardShape)
                )
            }
        )
    }
}

private val HandleMetal = Brush.verticalGradient(listOf(Color(0xFFF0CE7C), Color(0xFFDDA21F), Color(0xFF7E5413)))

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
