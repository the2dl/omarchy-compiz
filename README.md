# omarchy-compiz

Compiz-style eye candy for [Omarchy](https://omarchy.org/): a Hyprland plugin
that brings back burning, shattering and genie windows, plus desktop weather,
ambient scenes, water ripples, pointer effects, wobbly windows and springy
workspaces. Everything can be set from a panel on the Omarchy bar, from the
Omarchy menu, or with a small command-line tool.

## What's in it

**Window open/close effects**

| effect    | what it does                                                        |
|-----------|---------------------------------------------------------------------|
| `shatter` | the pane cracks, then 3D glass shards tumble out toward you         |
| `burn`    | a slow Compiz-style fire: flames, sparks, smoke, scorch and char    |
| `dust`    | vaporize into thousands of wind-swept colored dust particles        |
| `lamp`    | magic lamp / genie into the dock (bottom center) or the pointer     |
| `decode`  | digital de-rez in your Omarchy theme colors, with a scan bar        |
| `pop`     | shrink + defocus + fade                                             |
| `glide`   | sink downward + fade                                                |
| `none`    | leave it to Hyprland's own animation                                |

Any effect works for opening and closing; opening plays it in reverse (the
shards fly in, the window springs out of the dock).

**Bar panels and popups.** The Omarchy bar's panels and its tray/media popups
unfold out from under the bar (or decode, pop, glide).

**Desktop scenes**, one at a time: snow (piling up on window tops and along
the bottom of the screen), rain (splashes, mist, lightning storms), live
**Follow weather** (tracks your local Open-Meteo conditions with a theme-adapted
living sky, moving sun and real-phase moon, twinkling stars, drifting clouds,
fog, rain and snow), the Matrix's digital rain, autumn leaves, cherry blossoms,
fireflies, a starfield with shooting stars, and an aurora. Scenes pause on a
monitor showing a fullscreen window, on the lock screen and while the display
sleeps.

**Water.** Click empty desktop and a ripple rolls across the wallpaper,
really refracting it. In the rain, raindrops ripple it too.

**Pointer.** A sparkle trail, shake-to-find rings, and firepaint: hold
Super+Shift and move the mouse to draw fire that burns out in a few seconds.

**Motion.** Wobbly windows (`subtle`, `classic`, `jelly`) and spring-driven
workspace switching (`glide`, `bounce`, `jelly`).

## Requirements

- Omarchy with Hyprland **0.57 or newer** and its Lua config
  (`~/.config/hypr/*.lua`). Tested on Hyprland 0.57.2, on aarch64
  (Asahi). It uses no function hooks, so it builds on x86_64 the same way.
- `cmake`, `gcc` and the Hyprland headers, which ship with the `hyprland`
  package on Arch: `sudo pacman -S --needed cmake gcc`
- `foot` for the preview button (Omarchy's default terminal).

## Install

```sh
git clone https://github.com/the2dl/omarchy-compiz.git ~/Projects/omarchy-compiz
cd ~/Projects/omarchy-compiz
make install        # plugin, omarchy-compiz-ctl, bar widget
make install-menu   # optional: Omarchy menu → Appearance → Window Effects
```

Load it from `~/.config/hypr/looknfeel.lua`: add this at the end. Saving the
file loads the plugin straight away.

```lua
hl.plugin.load(os.getenv("HOME") .. "/.local/lib/hyprland/omarchy-compiz.so")

hl.config({
  plugin = {
    omarchy_compiz = {
      open_effect  = "pop",
      close_effect = "shatter",
    },
  },
})
```

`omarchy-compiz-ctl` and the bar panel write their changes into that
`omarchy_compiz = { … }` block, so keep it even if it starts out empty.
The block can live in any `.lua` file under `~/.config/hypr` (a per-machine
file in your dotfiles, say); the tool finds it.

Put the widget on the bar:

```sh
omarchy bar put omarchy-compiz --section right
```

### After a Hyprland update

A plugin only loads into the Hyprland it was built against. After Hyprland
updates, log out and back in, then rebuild:

```sh
cd ~/Projects/omarchy-compiz && git pull && make reload
```

Until then the plugin refuses to load and shows a notification saying so;
it never crashes Hyprland. `make reload` checks the running Hyprland matches
the headers before it touches anything.

### Uninstall

```sh
make uninstall
```

Then remove the `hl.plugin.load` line and the `omarchy_compiz` block from
`looknfeel.lua`.

## Controlling it

**Bar panel.** Click the sparkles icon for a panel with every setting;
right-click turns all effects on or off. It works with the keyboard too:
j/k move between rows, h/l change a row, Enter opens a dropdown or flips a
switch, p plays a preview. `omarchy-shell omarchy-compiz open` opens it from a
keybinding.

**Omarchy menu.** Appearance → Window Effects, after `make install-menu`. Jump
straight there with `omarchy menu summon window-effects`.

**Command line.** Changes are saved to `looknfeel.lua` and applied at once:

```sh
omarchy-compiz-ctl set close_effect burn
omarchy-compiz-ctl set -q ambient aurora ambient_amount heavy   # several at once, quietly
omarchy-compiz-ctl get duration_ms
omarchy-compiz-ctl preview        # open and close a test window
omarchy-compiz-ctl toggle         # all effects on/off
omarchy-compiz-ctl dump           # every live value as JSON
```

## Options

All of them go in the `omarchy_compiz = { … }` block.

| option                   | default   | notes                                                        |
|--------------------------|-----------|--------------------------------------------------------------|
| `enabled`                | `true`    | master switch                                                |
| `open_effect`            | `pop`     |                                                              |
| `close_effect`           | `shatter` |                                                              |
| `duration_ms`            | `550`     | 50–5000                                                      |
| `open_duration_ms`       | `0`       | 0 = use `duration_ms`                                        |
| `close_duration_ms`      | `0`       | 0 = use `duration_ms`                                        |
| `burn_duration_ms`       | `2000`    | fire's own duration, 0 = `duration_ms`                       |
| `decode_theme_colors`    | `true`    | decode reads the current Omarchy theme's colors.toml          |
| `lamp_target`            | `dock`    | `dock` (bottom center of the monitor) or `cursor`            |
| `replace_open_animation` | `true`    | skip Hyprland's `windowsIn`/`fadeIn` while an open effect runs |
| `snow`                   | `false`   | desktop snow (see below)                                     |
| `snow_amount`            | `normal`  | `light`, `normal`, `heavy`, `blizzard`                       |
| `snow_wind`              | `breezy`  | `calm`, `breezy`, `windy`; gusts come and go                 |
| `snow_layer`             | `front`   | `front` of windows or `behind` them                          |
| `snow_settle`            | `true`    | snow builds up on window tops (and falls off when you move one) |
| `rain`                   | `false`   | desktop rain (see below)                                     |
| `rain_amount`            | `rain`    | `drizzle`, `rain`, `downpour`, `storm` (lightning)            |
| `rain_layer`             | `behind`  | `behind` windows or in `front` of them                        |
| `wobbly`                 | `false`   | wobbly windows, via Hyprland's own `decoration:wobble`        |
| `wobbly_style`           | `classic` | `subtle`, `classic`, `jelly`                                  |
| `workspace_motion`       | `off`     | `glide`, `bounce`, `jelly`; `off` leaves it to your config    |
| `matrix`                 | `false`   | matrix digital rain (see below)                              |
| `matrix_color`           | `green`   | `green`, or `theme` for the Omarchy accent color             |
| `matrix_amount`          | `normal`  | `sparse`, `normal`, `dense`                                   |
| `matrix_layer`           | `behind`  | `behind` windows (dims the wallpaper a little) or `front`     |
| `panel_effect`           | `unfold`  | Omarchy bar panels and popups: `unfold`, `decode`, `pop`, `glide`, `none` |
| `panel_duration_ms`      | `300`     | 80–2000                                                      |
| `ambient`                | `none`    | `leaves`, `blossoms`, `fireflies`, `stars`, `aurora`          |
| `ambient_amount`         | `normal`  | `light`, `normal`, `heavy`                                    |
| `ambient_color`          | `natural` | `natural`, or `theme` to color the scene with the Omarchy accent colors |
| `ambient_layer`          | `behind`  | leaves, blossoms, fireflies: `behind` or `front` (stars and aurora are always behind) |
| `water`                  | `false`   | clicking the desktop ripples the wallpaper; raindrops too in the rain |
| `follow_weather`         | `false`   | live local weather sky (sun/moon arc, real lunar phase, clouds, wind direction, shooting stars, fog, rain/snow) |
| `cursor_trail`           | `none`    | `sparkles`                                                    |
| `cursor_find`            | `false`   | shake the mouse to show the pointer                           |
| `firepaint`              | `false`   | hold Super+Shift and move the mouse to draw fire              |

Snow, rain, matrix and a scene can technically run together; the bar panel
and menu treat them as one choice.

## Performance

On an M-series MacBook running Asahi at 2880×1864, a starfield adds about
0.3% of one CPU core to Hyprland and no measurable battery draw; the
shaders run on the GPU. Water keeps one copy of the screen (about 21 MB at
that size) once you've clicked; matrix keeps a 1.7 MB glyph texture. Pointer
effects and water cost nothing until they're triggered, and redraw only the
area around themselves.

## How it works

Hyprland's function hooks only work on x86_64, so the plugin uses none. It
works through Hyprland's own interfaces instead, which is what makes it run
on ARM:

- **Open** — a `Render::IWindowTransformer` is attached when the window maps.
  Hyprland renders the window into an offscreen buffer every frame and hands it
  to the transformer, which draws it through the effect shader.
- **Close** — Hyprland snapshots the window's last frame into a fadeout. On the
  next frame the plugin takes that fadeout out of Hyprland's list (so Hyprland's
  own slide/fade doesn't play), keeps the snapshot texture alive, and draws it
  through the shader with `t` going 0 → 1 from a custom pass element after the
  windows are drawn.
- Some clients — foot, Omarchy's default terminal, among them — unmap by
  committing a null buffer, so Hyprland's snapshot holds the border and shadow
  but no content (Hyprland's stock fade-out shows an empty frame for them too).
  The plugin keeps a reference to each window's latest surface texture (no copy)
  and, when the snapshot came out empty, lays it back under the border.

Shaders are in `src/Shaders.hpp`; each is a few dozen lines of GLSL ES 3.0 and
uses the same uniforms (`u_t`, `u_win`, `u_src`, …), so adding an effect is a
new fragment shader plus one line in `parseEffect`.

Scenes, weather, water and pointer effects are custom pass elements drawn
after the wallpaper, after the windows or last of all. Water copies the
framebuffer right after the wallpaper is drawn and redraws it displaced.
The bar panel effects take a live texture of the panel's surface and draw it
through the same shaders, then hand back to the real surface.

## License

MIT
