# Maple menu — element study

Source: `.scratch/refs/maple/src/source/menu/`. All widgets are hand-drawn (`draw->*`) on top of
stock ImGui `ItemAdd`/`ButtonBehavior`; no ImGui widget styles survive except `Alpha`, `ItemSpacing`,
`WindowPadding`. Numbers below are taken from `menu/settings/elements.h` and `variables.h`.

## Shared metrics (`elements.h:11-31`, `variables.h:13-22`)
- content: `window_padding{14,7}`, `padding{7,7}`, `spacing{7,7}`
- widgets: `checkbox_size{14,14}`, `slider_height{12}`, `dropdown_height{18}`, `color_size{24,14}`, `key_size{30,14}`, `padding{7,7}`, `spacing{7,7}`
- section rail: `size{30,30}`, `height{20}`
- window: `titlebar{20}`, `scrollbar_size{2}`, `shadow_size{30}`, `shadow_alpha{0.3}`, `rounding{4}`, `spacing{5,6}`, `padding{0,0}`
- Row pattern everywhere: `rect = CursorPos .. CursorPos + {avail_width, widget_h}` → `ItemSize` → `ItemAdd` → `ButtonBehavior`. Labelled variants add a fixed 14px label band above the track (`slider.cpp:213`, `dropdown.cpp:125`).

## Animation technique
- Global menu fade: `menu_alpha = clamp(alpha + fixed_speed(8.f) * (opened?1:-1), 0,1)` (`gui.cpp:145`), `fixed_speed(s) = s / io.Framerate` (`settings/functions.h:32`) → 8 units/s, i.e. 125 ms full fade, frame-rate normalised by framerate rather than DeltaTime. Early-out below 0.01 (`gui.cpp:147`). Applied as a single `PushStyleVar(ImGuiStyleVar_Alpha, menu_alpha)` (`gui.cpp:152`), and every colour goes through `get_clr`, which multiplies `style.Alpha * alpha` (`draw.cpp:3-9`). One scalar fades the whole hierarchy; nothing is per-widget.
- `AnimatedWindow` (`animations/animations.cpp:93-144`): fade ±5/s (200 ms), `scale = 0.92 + 0.08*alpha`, window resized around its centre each frame (`122-128`), ending popped through one `End()`.
- No easing functions, no springs, no per-frame lerp of positions except that scale. Hover states are binary colour switches, not transitions.
- Button ripple (`animations.cpp:46-91`): per-`ImGuiID` state in a static `ImVector`, `time += DeltaTime*4`, radius = `progress * max(w,h)*1.2`, alpha `(1-progress)*0.35`, clipped to the button rect, erased at progress>1.
- Header shine (`animations.cpp:5-44`): `s_shineX += speed*200*DeltaTime`, wrapped past bar width, drawn as two `AddRectFilledMultiColor` quads (clear→full→clear) on the 3px accent line at `WindowPos.y+24`.
- Textfield caret: `CursorAnim += DeltaTime`, visible while `fmod(CursorAnim, 1.20f) <= 0.80f` → 1.2 s period, 0.8 on / 0.4 off (`textfield.cpp:1096-1097`), 1px wide with 0.5/1.5 px insets (`1099`).
- Window shadow: `AddShadowRect(pos, pos+size, WindowShadow, 30px, offset(angle,dist), ShadowCutOutShapeBackground, rounding)` (`window.cpp:443-451`).
- `fade_rect_filled` (`draw.cpp:129-141`): fill white, then rewrite the vertex colours along a projected gradient (`set_linear_color_alpha`, `draw.cpp:103-127`). Any rect becomes a 4-corner or directional gradient in one draw call; every widget body is `background_two→background_one` vertically. Selected/active states invert the pair (`section.cpp:104-107`).

## Checkbox / toggle (`checkbox.cpp:3-38`)
- 14×14 box, full-width item rect, `ButtonBehavior` over box **plus label width** (`17`, `24`) → label click toggles.
- Toggle on **press**, not release (`25-26`).
- Body inset 2px, then outer 1px border (`stroke_two`, or accent when `hover_hightlight`), inner 1px border at +1 (`31-32`) — the double stroke is what reads as bevel.
- Compound rows place a keybind / 1–3 colour swatches by absolute cursor from `GetWindowWidth()-size-padding` and restore the saved cursor afterwards (`47-51`, `61-64`, `75-86`, `120-128`), so right-aligned addons need no layout maths.
- Copy: **one item rect, clickable region extended by measured label width**; make the label part of the hit test, not decoration.

## Slider (`slider.cpp:4-274`)
- Behaviour is a fork of ImGui's `SliderBehaviorT`; track drawn 12px high, 7px overhang each side for the grab (`249`).
- `grab_sz = 13` hardcoded, `grab_padding = 2` (`14-16`); usable range inset by half a grab.
- Drag lock: mousedown → `SetActiveID` + `SetFocusID` + `FocusWindow`, `ActiveIdUsingNavDirMask |= Left|Right` (`241-244`). While `ActiveId == id` and LMB down the value follows the cursor even outside the rect; `ClearActiveID` on release (`37-39`). Nothing else can steal it.
- Click near the knob (±1px) stores `SliderGrabClickOffset` so the knob doesn't jump; elsewhere the offset is 0 and the knob teleports to the cursor (`50-51`).
- `t` is saturated and the rounded value is compared before writing (`112`, `140-144`) → no overshoot past min/max, no spurious change events.
- Fill is drawn from track start to `grab_bb.Max.x - 6` (`263`), not from a recomputed ratio, so fill and knob can never disagree.
- Display appends `"/max"` when the format has no `/` (`256-259`) — "35.0/100" with zero extra layout.
- Copy: **drag state belongs to `ActiveId`, not the widget**; the ±1px click-offset test is what makes a 13px knob usable on a 6px track.

## Dropdown (`dropdown.cpp:49-248`)
- Closed control 18px (or 14+18 with label), popup height `15*visible + 3*(n-1) + 6`, max 12 visible (`62-64`); width `max(control, longest_item + 46)` (`205-218`).
- Opens on press; reopening resets popup scroll to 0 (`145-148`).
- Closes only via ImGui's popup stack (`EndPopup`, `169-178`) — click-outside, Esc, or selecting. No manual close flag; item selection is `hovered && MouseClicked[0]`, no release semantics (`21`).
- Popup frame = 3 nested rects (outer stroke, inner stroke, background), interior padding by `set_cursor_pos(3,3)` inside a `BeginGroup` (`90-95`).
- Chevron is a glyph from the icon font, swapped `"A"`/`"B"` for open/closed (`157`) — free animation-less state indicator.
- Copy: **reopen scroll reset + measured `longest+46` width**; a dropdown that remembers scroll from last time feels broken.

## Keybind (`keybind.cpp:173-307`)
- 30×14 button; VK-indexed name table `keys[0..0xA5]` with `"-"` holes, read unguarded (`198`) — out-of-range key = OOB read.
- On click: `memset(io.MouseDown)`, `memset(io.KeysDown)`, `*key = 0`, then `SetActiveID` (`212-221`). The click that focuses the widget is wiped from ImGui's own state so it cannot immediately bind itself.
- Capture order: mouse buttons 0..4 → `0x01..0x06` (`228-250`); else first key with `io.KeysDown[i]` true in `0x08..0xA5` (`252-259`). Binds on **held state, not edge** — holding a key while clicking binds it.
- Escape cancels and clears the bind (`261-263`); active widget shows `"-"` (`203-205`).
- RMB opens a popup with Hold/Toggle/Always, 60×15 selectables, anchored at `rect.Max.y+3` (`270-300`).
- Copy: **flush ImGui's key/mouse arrays when you enter capture mode**; without it every bind binds the click that started it.

## Colour edit (`coloredit.cpp:102-200`)
- Swatch 24×14: alpha checkerboard, then colour→colour−0.2 vertical gradient over it (`119-120`) — shaded swatch, no second rect.
- Picker is ImGui's, rescaled: SV square 150, bar width 13, wheel thickness 8% of SV, triangle radius `inner − 2.7%`, bar arrow halves 20% of bar width (`166-183`).
- Hue-preservation hack around greys (`79-100`): restore saved H when S==0 or V==0, saved S when V==0.
- Clipboard: internal static colour **plus** hex string to OS clipboard; paste only if text starts `#` with len 7 or 9 (`9-77`) → copy/paste across panels and to external tools.
- Copy: **hex-to-OS-clipboard with an internal fallback buffer**.

## Section rail / tabs (`section.cpp`, `child.cpp:33-75`)
- Rail button 30×30, icon alpha `1.0` active / `0.5` inactive, gradient inverted when selected (`section.cpp:25-31`) — dimming instead of a second palette entry.
- `sub_section` width = `(window - 2*padding - ItemSpacing*(n-1))/n`; selected tab repaints a 1px line in background colour over its bottom border after the border is drawn (`111-112`), faking a tab that merges into the page.
- Child subtabs: `tab_h = titlebar+4`, `tab_w = width/count`, hit test `IsMouseHoveringRect` and select on **click or release** (`child.cpp:42-53`); active tab gets a 2px accent line along the top (`72`). State lives in a static `unordered_map<ImGuiID, int>` (`11-31`), surviving frames but leaking one entry per window id.
- Copy: **draw the border first, then erase the selected edge with a background-coloured line** — the cheapest "open tab" illusion.

## Scrollbar (`window.cpp:490-595`)
- Frame rect shrunk `-2 x`, `-10 y` (`511`), grab height `clamp(track * avail/contents, GrabMinSize, track)` (`517`).
- Click-to-seek vs drag handled on `ActiveIdIsJustActivated`: outside the grab it jumps and re-anchors `ScrollbarClickDeltaToGrabCenter` after the move (`536-553`).
- Grab painted flat accent (`563`) under a `disable_scrollbars` setting; height fade-out when the frame is shorter than a row (`502-509`).

## Draw primitives worth stealing (`draw.cpp`)
- `text_clipped` (`200-227`): alignment via `ImMax`, CPU fine clip only when the box overflows — cheap and exact.
- `text_clipped_outline` (`229-237`): 4 offset passes of `text_clipped` + the real pass. Every label in the menu.
- `rect` (`274-283`): `+0.5px` and `PathStroke` for a crisp 1px hairline; `rect_filled` falls back to `PrimRect` when rounding < 0.5 (`285-299`).
- `get_clr` (`3-9`) is the single place alpha is composed — do not multiply alpha ad hoc if you copy this.
