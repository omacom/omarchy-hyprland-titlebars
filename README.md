# omarchy-hyprland-titlebars

A native Hyprland plugin that gives Omarchy's floating workspace mode its window titlebars. It draws theme-neutral titlebars on floating windows; dragging one moves the window, and a maximized window dragged by its titlebar comes back to its floating size under the pointer.

Omarchy core has no build step, so the plugin ships as its own package, `omarchy-hyprland-titlebars`, which [omarchy-pkgs](https://github.com/omacom/omarchy-pkgs) builds from this repository's GitHub releases. Omarchy loads it from its Lua config only while a workspace floats, from a fixed path:

```lua
hl.plugin.load("/usr/lib/omarchy-hyprland-titlebars/titlebars.so")
```

That path is a contract with Omarchy core. The plugin still registers itself with Hyprland as `hyprbars` and keeps the `hl.plugin.hyprbars.add_button()` Lua interface and the `plugin.hyprbars.*` options, because Omarchy's config is written against those names.

## Origin and license

This is a fork of Hypr Development's [BSD-licensed hyprbars](https://github.com/hyprwm/hyprland-plugins/tree/main/hyprbars). The source was adapted from the Omarchy Windows 98 theme's `vendor/hyprbars` fork ([theme project](https://github.com/omacom/omarchy-98-theme)), which supplies Hyprland 0.56 Lua API support and safe coexistence with the earlier Windows XP fork. Colors, font, rounding, and actions are supplied by Omarchy's configuration; no theme styling is embedded in the renderer.

The original hyprbars license is in `LICENSE` (BSD-3-Clause). Omarchy's changes are under the MIT license in `LICENSE.MIT`. The package installs both under `/usr/share/licenses/omarchy-hyprland-titlebars/`.

## Added options

These are in addition to the upstream `plugin.hyprbars` titlebar settings.

| Option | Default | Behavior |
| --- | --- | --- |
| `enabled` | false | Upstream defaults to true. Off here, so a plugin left loaded after the config stops configuring it draws nothing. |
| `bar_app_icon` | false | Shows the app's icon in the titlebar, with the title or on its own when `bar_title_enabled` is false. Unclaimed `org.omarchy.*` windows fall back to the `omarchy` icon; windows without an icon stay blank. |
| `bar_color_inactive` | transparent | Inactive titlebar color; transparent falls back to `bar_color`. |
| `workspace_tag` | empty | When set, titlebars apply only to floating windows with this tag. Removing the tag or tiling the window immediately releases titlebar space. |

## Following a window's own decorations

The `hyprbars:no_bar` window rule hides the titlebar outright when true. Set to `"csd"`, it hides it only while the window draws its own decorations:

```lua
hl.window_rule({ match = { class = "google-chrome" }, ["hyprbars:no_bar"] = "csd" })
```

A window that asks the compositor for server-side decorations through xdg-decoration then gets a titlebar, and one that asks for client-side ones, or does not ask, gets none. A Chromium browser asks according to its "Use system title bar and borders" setting, so the titlebar follows that setting, live, and never doubles the browser's own frame.

## Titles

A titlebar shows the name of the app the window belongs to, when a desktop entry claims the window's class through `StartupWMClass` or its file name, and the window's own title otherwise. A web app titles its window with its page or just its domain, so this is what keeps `web.whatsapp.com` reading WhatsApp. A web app's window is named after the address it opened at, and its entry names only the window the app starts at, so a window opened further into the app, such as `chrome-app.hey.com__messages_new-Default` from an email link, goes to the entry whose `StartupWMClass` is on the same host (`chrome-app.hey.com__-Default`) when none names it outright. Entries are read from `$XDG_DATA_HOME/applications` and then `$XDG_DATA_DIRS`, so a user's own entry wins, and an entry added while Hyprland runs is picked up within a couple of seconds.

## Icons

With `bar_app_icon` on, the icon is the `Icon` of the desktop entry that claims the window, looked up under hicolor in the same data directories: `scalable/apps` first, then the largest fixed size, then `/usr/share/pixmaps`.

An entry may name another icon for titlebars with `X-Omarchy-Titlebar-Icon`. A launcher icon is often drawn as a window of its own, such as a terminal with the app's logo in it, which reads as a window inside a window on a titlebar, so the entry can point at the logo alone:

```ini
Icon=omarchy-agent-claude
X-Omarchy-Titlebar-Icon=omarchy-agent-claude-logo
```

The value is an icon name or an absolute path, as `Icon` is. When it names nothing that is installed, the titlebar shows the entry's `Icon`, so an entry can name an icon only some icon sets draw.

## Resizing from the top

A titlebar sits over the window's top border, and Hyprland measures the band it resizes from out of the window's content, so that band lands under the titlebar, where a press drags the window instead. With `general:resize_on_border` on, the titlebar takes over the top edge itself: a press in the band from the titlebar's top 4 pixels out over the border and `general:extend_border_grab_area` resizes the window from its top, or from a top corner past either end. Hyprland doesn't point that band out either, so the titlebar shows the resize cursor over it.

## Drawn button icons

A button's `icon` is text, drawn in whichever font has the glyph, so a row of them never quite shares a box, a baseline or a stroke. A button may name a `shape` instead, which the plugin draws itself: `minimize`, `maximize`, `tile` or `close`.

```lua
hl.plugin.hyprbars.add_button({
  bg_color = "rgb(24283b)", fg_color = "rgb(c0caf5)", size = 20, icon = "□", shape = "maximize",
  action = [[hyprctl dispatch 'hl.dsp.window.fullscreen({ mode = "maximized", action = "toggle", window = "address:%WINDOW%" })']],
})
```

The shapes share one frame, half the button's size, and one stroke, a twentieth of it, laid out in whole physical pixels at every monitor scale. `tile` is the `maximize` square split into a master pane and a stack of two. `icon` stays required: it is what a shape this build doesn't know falls back to, and what an older build shows.

## Images

The bar and its buttons can be drawn from image files, for looks a color and a glyph can't reach. Everything here is off until set. Paths are absolute, to an SVG or a PNG, and a file that is missing or won't load leaves what would be drawn without it.

| Option | Default | Behavior |
| --- | --- | --- |
| `bar_image` | empty | Drawn over `bar_color`, at the bar's height in physical pixels and stretched across its whole width. Use a design that is the same all the way along: stripes, a vertical gradient, a bevel. |
| `bar_image_inactive` | empty | The same for a window without focus; empty uses `bar_image`. |
| `bar_text_plate` | transparent | Color behind the title, and the app's icon with it, as tall as the title's text, so it reads over a patterned bar. |
| `bar_text_plate_padding` | 0 | How far that plate reaches past the title on each side. |
| `col.text_inactive` | transparent | Title color of a window without focus; transparent uses `col.text`. In Lua, `col = { text_inactive = "rgb(808080)" }`. |

A button takes `image`, `image_inactive` and `image_hover`, drawn at its `size` in place of its face and its icon. The last two fall back to `image`, and a button with an `image_hover` skips the hover highlight. `align` puts a button on the `"left"` or `"right"` whatever `bar_buttons_alignment` says, so one bar can have buttons on both sides; each side fills inward in the order its buttons were added.

```lua
hl.plugin.hyprbars.add_button({
  bg_color = "rgb(c0c0c0)", fg_color = "rgb(000000)", size = 16, icon = "×", shape = "close", align = "left",
  image = "/path/to/close.svg", image_inactive = "/path/to/close-inactive.svg", image_hover = "/path/to/close-hover.svg",
  action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']],
})
```

Images are kept until the config reloads, which reads the files again.

## Window frames

A frame goes around the window and its titlebar, drawn from one square image cut in nine as CSS's `border-image` is: the corners stay as they are and the edges repeat between them, a whole number of times. Every window gets one, tiled or floating, whether or not titlebars are enabled. Without an image there is no frame.

| Option | Default | Behavior |
| --- | --- | --- |
| `frame_image` | empty | An SVG or a PNG. One that can't be drawn leaves no frame and no room for it. |
| `frame_image_inactive` | empty | The same for a window without focus; empty uses `frame_image`. |
| `frame_size` | 12 | Width of the frame, up to 128. |
| `frame_slice` | 12 | Side of the image's corners, in its own pixels. |
| `frame_repeat` | 12 | Length of what repeats between the corners, in its own pixels. The image is square, so its side is this and two corners, at most 1024. |

```lua
hl.config({
  general = { border_size = 0, extend_border_grab_area = 16 },
  plugin = { hyprbars = { frame_image = "/path/to/knit.svg", frame_size = 15, frame_slice = 20, frame_repeat = 24 } },
})
```

The frame rounds with the window, so draw the image with square corners. Inside a rounded corner the image's middle shows, so fill it in. Hyprland's own border still draws between the window and the frame unless `border_size` is 0, and windows resize from as much of the frame as `extend_border_grab_area` covers.

The `hyprbars:no_frame` window rule leaves a window without one.

## Button hover

A button under the pointer is highlighted in its own icon color at low opacity, so the effect follows any theme without a setting of its own.

## Window targeting with `%WINDOW%`

Button `action` commands and `on_double_click` may contain `%WINDOW%`. Every occurrence is replaced synchronously with the clicked titlebar's window address, such as `0x1234abcd`, before the command is spawned. Use it to keep asynchronous actions targeted at the clicked window when focus changes before the command runs:

```lua
hl.plugin.hyprbars.add_button({
  bg_color = "rgb(f7768e)", fg_color = "rgb(1a1b26)", size = 18, icon = "×",
  action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']],
})
```

The replacement contains only `0x` and hexadecimal digits; no window title or other application-controlled text enters the command.

## Window drags, for snapping

Omarchy's window snapping is written in Lua, and Hyprland tells Lua nothing about a window being dragged. The plugin reports every move drag, by a titlebar, `Super` + drag or an app's own titlebar, as it goes:

```lua
hl.on("hyprbars.drag_start", function(window, x, y, tiled, from_x, from_y) end) -- the first motion, not a plain click
hl.on("hyprbars.drag_move", function(window, x, y, tiled, from_x, from_y) end)  -- every motion after
hl.on("hyprbars.drag_end", function(window, x, y, tiled) end)                   -- as Hyprland finishes the drop
```

`x` and `y` are the pointer in layout coordinates. `tiled` is true for a tiled window, which Hyprland floats only while it is dragged.

`from_x` and `from_y` are where the window was picked up, as its `at`, the same in every `drag_move` of that drag, so a handler that lost its state at a config reload still knows. By `drag_start` Hyprland has already moved the window by that first motion, so `window.at` is a step further on.

`drag_end` comes as Hyprland's own handling of the drop ends, with the window where it was dropped, tiled or grouped if the drop did that. Its handler still runs inside the drop: it can move and resize the window, but a window maximized from there later unmaximizes to the maximized size, so defer that with a timer. Every `drag_start` gets exactly one `drag_end`, also when the window closes or the plugin is unloaded in the middle of the drag. A closing window is still passed, on its way out; one that is already gone is `nil`.

Two functions tell Lua how big a window really is:

- `hl.plugin.hyprbars.extents(window)` gives `{ left, top, right, bottom }`, what the titlebar and border add around the window's content.
- `hl.plugin.hyprbars.limits(window)` gives `{ min = { x, y }, max = { x, y } }`, the smallest and largest content size the app takes, with only the sides it actually limits.

Both take a window object or a selector such as `"address:0x1234abcd"`, and give `nil` when there is no such window. Any other argument is reported as a config error.

A floating window tagged `snap-restore:WxH/SWxSH` gets `WxH` back on the first motion of a drag, with the pointer on the same spot of it, and loses the tag; `from_x` and `from_y` are then where that put it. If it is no longer `SWxSH`, it was resized since: it keeps its size and only loses the tag. A tiled window, floated only for its drag, keeps both.

## Hyprland ABI

A Hyprland plugin is only compatible with the exact Hyprland build whose headers it was compiled against, and Hyprland refuses to load a mismatched build. The package in omarchy-pkgs is rebuilt whenever `hyprland` changes, and the same automated bump moves its `hyprland=` dependency to the version it was rebuilt against, so the package always demands the Hyprland it loads into.

Plugin-owned C++ symbols have an `OmarchyFloating` prefix and the library is built with `-fno-gnu-unique`, so it can be unloaded and reloaded cleanly alongside other hyprbars forks such as the Windows XP theme's. Do not use whole-library hidden visibility: Hyprland shares inline state through its headers.

## Layout

The plugin source sits at the top level and builds with CMake. `tools/verify.py` is a nested-compositor verifier, with `pointer.c` and the wlr virtual pointer protocol it uses to drive real pointer input; it is not part of the build.

## Building

With the Hyprland headers from the `hyprland` package installed:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

To release, make a GitHub release tagged `vX.Y.Z` with notes on what changed. omarchy-pkgs watches this repository's releases and turns each new one into a package update within the hour, built from the tag's source tarball.

## Verifying

```bash
python3 tools/verify.py build/titlebars.so
```

The verifier needs a running Hyprland session with exactly one Hyprland instance, plus `foot`, `grim`, `wayland-scanner`, `wayland-protocols`, `pkg-config`, and a C compiler. It starts a disposable nested Hyprland with its own runtime directory and never loads the candidate library into the parent compositor. It checks repeated load/reload/unload, interleaved with the Windows XP fork when `/usr/lib/omarchy-windows-xp/hyprbars.so` is installed, and that a loaded plugin the config no longer configures reserves no titlebar space. It then exercises real pointer titlebar dragging to the screen edges without snapping or losing the titlebar off the top, double-click maximize, and restoring a maximized window by dragging its titlebar. It follows `hyprbars.drag_*` from handlers the config registers during a reload, for a titlebar drag, a drag started by a bind as `Super` + drag is, and a tiled window's, and checks that `drag_start` says where the window lay before the drag moved it, that a drag ends exactly once when its window closes or the plugin is unloaded under it, that `extents` and `limits` survive arguments that are no window, that a `snap-restore` tag gives the size back or, after a resize, only goes, and that Hyprland logs no error about the plugin's events. A two-window regression check deliberately delays button and double-click commands and changes focus before they run, to verify that actions keep the clicked window as their target. A final check confirms that `workspace_tag`-scoped titlebars release their space immediately when a window is tiled or untagged.

Screenshots and logs go to `/tmp/omarchy-hyprland-titlebars-verification` by default; pass `--artifacts DIR` to change it.
