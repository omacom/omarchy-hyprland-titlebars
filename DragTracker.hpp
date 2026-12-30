#pragma once

// What Lua needs for window snapping (Omarchy's default/hypr/window-snapping.lua),
// from Hyprland 0.57's drag controller.
//
// Events, for every window move drag (a titlebar, SUPER + mouse, an app's own
// titlebar), each with (window, x, y, tiled): the pointer in layout coordinates,
// and whether the window is tiled (Hyprland floats it only while it is dragged):
//   hyprbars.drag_start   the first motion; a click without motion reports nothing.
//                         Two more arguments, (from_x, from_y): where the
//                         window was picked up, as its `at`. Hyprland has
//                         moved it by this motion already, so that is where it
//                         lay before, or where a restore (below) put it.
//   hyprbars.drag_move    each motion after, with the same (from_x, from_y):
//                         Lua's own drag state goes at a config reload.
//   hyprbars.drag_end     as Hyprland's own handling of the drop ends: the window
//                         lies where it was dropped, tiled or grouped if the
//                         drop did that. Also when the window closes (still
//                         passed, on its way out) or the plugin unloads
//                         mid-drag.
// The drag_end handler still runs inside the drop. It can move and resize the
// window, but one maximized from there later unmaximizes to the maximized
// size: defer that with a timer.
// Every drag_start is followed by exactly one drag_end. A window that is gone
// by then is passed as nil.
//
// Lua functions, under hl.plugin.hyprbars. Both take a window object or
// selector, and return nil for no window; anything else is a config error:
//   extents(window) -> { left, top, right, bottom }
//       what decorations (a titlebar, a groupbar) and the border add around
//       the client area
//   limits(window)  -> { min = { x, y }, max = { x, y } }
//       the smallest and largest client size it takes, logical px, each side
//       only where there is a limit
//
// Restore on drag: a floating window tagged `snap-restore:WxH/SWxSH` (the size
// to go back to / the size it was snapped to) gets WxH back on its first
// motion, with the pointer on the same spot of it; the tag goes. A window no
// longer SWxSH was resized since: it keeps its size and the tag goes.

void initOmarchyFloatingDragTracker();
void exitOmarchyFloatingDragTracker();
