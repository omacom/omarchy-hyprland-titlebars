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

## Buttons

A button whose icon is a close (`×`), maximize (`□`) or minimize (`−`) sign has it drawn rather than set in a font. A font gives each sign its own size and weight and places it off the pixel grid, so at a fractional scale the minus blurs between two rows and the three disagree. Drawn, the three span one box a little under half the button, in one bold stroke of about 1.75 logical pixels, in whole device pixels, with the same room on every side of the sign. Any other icon stays text.

Buttons are laid out once, in device pixels, for drawing, hover and clicks alike. A button keeps the same room above, below and beside it: the space between it and the top and bottom of the bar is also the space to the bar's end and to the next button, so `bar_padding` and `bar_button_padding` no longer place the buttons. `bar_padding` still keeps the title clear of the bar's ends and the buttons.

The bar reserves `bar_height` as a whole number of device pixels on the window's monitor, the nearest one that the stroke centers in. Scaled, 30 at 1.25 is 37.5, which would land as 37 or 38 rows depending on where the window sits, so nothing could stay centered in it; the bar reserves 30.4 instead, 38 rows wherever it is.

## Button hover

A button under the pointer is highlighted in its own icon color at low opacity, so the effect follows any theme without a setting of its own. The highlight is a circle when windows have rounded corners (`decoration:rounding` above 0) and a square when they don't.

## Window targeting with `%WINDOW%`

Button `action` commands and `on_double_click` may contain `%WINDOW%`. Every occurrence is replaced synchronously with the clicked titlebar's window address, such as `0x1234abcd`, before the command is spawned. Use it to keep asynchronous actions targeted at the clicked window when focus changes before the command runs:

```lua
hl.plugin.hyprbars.add_button({
  bg_color = "rgb(f7768e)", fg_color = "rgb(1a1b26)", size = 18, icon = "×",
  action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']],
})
```

The replacement contains only `0x` and hexadecimal digits; no window title or other application-controlled text enters the command.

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

The verifier needs a running Hyprland session with exactly one Hyprland instance, plus `foot`, `grim`, `wayland-scanner`, and a C compiler. It starts a disposable nested Hyprland with its own runtime directory and never loads the candidate library into the parent compositor. It checks repeated load/reload/unload, interleaved with the Windows XP fork when `/usr/lib/omarchy-windows-xp/hyprbars.so` is installed, and that a loaded plugin the config no longer configures reserves no titlebar space. It checks that a titlebar button has the same room above, below and beside it and its sign in the middle. It then exercises real pointer titlebar dragging to the screen edges without snapping or losing the titlebar off the top, double-click maximize, and restoring a maximized window by dragging its titlebar. A two-window regression check deliberately delays button and double-click commands and changes focus before they run, to verify that actions keep the clicked window as their target. A final check confirms that `workspace_tag`-scoped titlebars release their space immediately when a window is tiled or untagged.

Screenshots and logs go to `/tmp/omarchy-hyprland-titlebars-verification` by default; pass `--artifacts DIR` to change it.
