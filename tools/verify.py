"""Verify omarchy-hyprland-titlebars lifecycle and pointer gestures in an isolated nested Hyprland.

The candidate library is only ever loaded into the disposable nested compositor,
never into the parent session.
"""
import argparse
import json
import os
import re
from pathlib import Path
import subprocess
import tempfile
import time

source = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('library', type=Path, help='built titlebars.so to test')
parser.add_argument('--artifacts', type=Path, default=Path('/tmp/omarchy-hyprland-titlebars-verification'))
args = parser.parse_args()
args.library = args.library.resolve()
if not args.library.is_file():
  parser.error(f'{args.library} does not exist')
args.artifacts.mkdir(parents=True, exist_ok=True)

with tempfile.TemporaryDirectory(prefix='oht-') as scratch:
  scratch = Path(scratch)
  for kind, target in [('client-header', 'pointer-protocol.h'), ('private-code', 'pointer-protocol.c')]:
    subprocess.run(['wayland-scanner', kind, str(source / 'wlr-virtual-pointer-unstable-v1.xml'), str(scratch / target)], check=True)
  subprocess.run(['cc', str(source / 'pointer.c'), str(scratch / 'pointer-protocol.c'), '-I', str(scratch), '-lwayland-client', '-o', str(scratch / 'pointer')], check=True)
  unconfigured = scratch / 'unconfigured'
  follows = scratch / 'follows'
  # A desktop entry of the test window's own, with an icon in one flat color
  # that a capture can be probed for, plus an Omarchy icon for org.omarchy.*
  # windows that have no entry of their own.
  icons = scratch / 'icons'
  no_title = scratch / 'no_title'
  data = scratch / 'data'
  (data / 'applications').mkdir(parents=True)
  (data / 'icons' / 'hicolor' / 'scalable' / 'apps').mkdir(parents=True)
  (scratch / 'icon.svg').write_text('<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect width="64" height="64" fill="#ff00ff"/></svg>')
  (data / 'icons' / 'hicolor' / 'scalable' / 'apps' / 'omarchy.svg').write_text(
    '<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect width="64" height="64" fill="#00ffff"/></svg>')
  (data / 'applications' / 'omarchy-titlebars-isolated-test.desktop').write_text(
    f'[Desktop Entry]\nType=Application\nName=Titlebars — isolated verification\nExec=true\nIcon={scratch / "icon.svg"}\n')
  config = scratch / 'hyprland.lua'
  config.write_text('''
hl.monitor({ output = "", mode = "1280x800@60", position = "0x0", scale = 1 })
hl.config({ general = { gaps_in = 8, gaps_out = 8, border_size = 2, resize_on_border = true }, animations = { enabled = false }, input = { follow_mouse = 0 }, misc = { disable_hyprland_logo = true, disable_splash_rendering = true } })
hl.window_rule({ name = "test-float", match = { class = ".*" }, float = true, size = { 600, 400 }, center = true })
local unconfigured = io.open("UNCONFIGURED", "r")
if unconfigured then unconfigured:close() end
local icons = io.open("ICONS", "r")
if icons then icons:close() end
local no_title = io.open("NO_TITLE", "r")
if no_title then no_title:close() end
if hl.plugin and hl.plugin.hyprbars and not unconfigured then
  hl.config({ plugin = { hyprbars = {
    enabled = true, bar_title_enabled = no_title == nil, bar_app_icon = icons ~= nil, bar_height = 30, bar_color = "rgb(24283b)", bar_color_inactive = "rgb(1a1b26)", col = { text = "rgb(c0caf5)" },
    button_rounding = 4, bar_text_align = "left", bar_text_font = "Sans", bar_text_size = 12, bar_part_of_window = true,
    on_double_click = [[hyprctl dispatch 'hl.dsp.window.fullscreen({ mode = "maximized", action = "toggle", window = "address:%WINDOW%" })']],
  } } })
  local follows = io.open("FOLLOWS", "r")
  if follows then
    follows:close()
    hl.window_rule({ name = "test-csd", match = { class = ".*" }, ["hyprbars:no_bar"] = "csd" })
  end
  hl.plugin.hyprbars.add_button({ bg_color = "rgb(f7768e)", fg_color = "rgb(1a1b26)", size = 18, icon = "×", action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']] })
end
'''.replace('UNCONFIGURED', str(unconfigured)).replace('FOLLOWS', str(follows)).replace('ICONS', str(icons)).replace('NO_TITLE', str(no_title)))
  parent_instances = json.loads(subprocess.check_output(['hyprctl', 'instances', '-j'], text=True))
  if len(parent_instances) != 1:
    raise RuntimeError('Verification expects exactly one parent compositor')
  parent_signature = parent_instances[0]['instance']
  parent_display = str(Path(os.environ['XDG_RUNTIME_DIR']) / parent_instances[0]['wl_socket'])
  env = dict(os.environ, XDG_RUNTIME_DIR=str(scratch), AQ_BACKEND='wayland', WAYLAND_DISPLAY=parent_display, HYPRLAND_NO_SD_NOTIFY='1', HYPRLAND_NO_SD_VARS='1', XDG_DATA_HOME=str(data))
  env.pop('HYPRLAND_INSTANCE_SIGNATURE', None)
  log = (args.artifacts / 'compositor.log').open('w')
  compositor = subprocess.Popen(['Hyprland', '--config', str(config)], env=env, stdout=log, stderr=log)
  terminal = None
  secondary = None

  def ctl(*argv):
    # Never let a plugin command reach the parent compositor.
    if argv[0] == 'plugin':
      signature = env.get('HYPRLAND_INSTANCE_SIGNATURE')
      if not signature or signature == parent_signature or env['XDG_RUNTIME_DIR'] != str(scratch):
        raise RuntimeError('Refusing to send a plugin command outside the nested compositor')
    result = subprocess.run(['hyprctl', *argv], env=env, capture_output=True, text=True, timeout=5, check=True)
    if result.stdout.startswith('Err') or "Couldn't" in result.stdout:
      raise RuntimeError(result.stdout)
    return result.stdout

  def client():
    return json.loads(ctl('clients', '-j'))[0]

  def pointer(commands):
    subprocess.run([str(scratch / 'pointer'), '1280', '800'], input='\n'.join(commands) + '\n', text=True, env=env, check=True, timeout=10)
    time.sleep(.15)

  def drag_to(x, y):
    window = client()
    start_x = window['at'][0] + min(window['size'][0] // 2, 220)
    start_y = window['at'][1] - 15
    commands = [f'move {start_x} {start_y}', 'wait 100', 'down', 'wait 120']
    for i in range(1, 21):
      commands += [f'move {round(start_x + (x - start_x) * i / 20)} {round(start_y + (y - start_y) * i / 20)}', 'wait 20']
    commands += ['wait 100', 'up']
    pointer(commands)
    return client()

  # The color of one pixel of the nested screen.
  def pixel(x, y):
    probe = scratch / 'probe.ppm'
    subprocess.run(['grim', '-t', 'ppm', '-g', f'{x},{y} 1x1', str(probe)], env=env, check=True)
    return tuple(probe.read_bytes()[-3:])

  def capture(name):
    monitor = json.loads(ctl('monitors', '-j'))[0]['name']
    subprocess.run(['grim', '-o', monitor, str(args.artifacts / f'{name}.png')], env=env, check=True)

  try:
    for _ in range(80):
      if compositor.poll() is not None:
        raise RuntimeError('Isolated compositor exited; inspect compositor.log')
      try:
        instances = json.loads(ctl('instances', '-j'))
      except (ValueError, subprocess.SubprocessError):
        instances = []
      if instances:
        env['HYPRLAND_INSTANCE_SIGNATURE'] = instances[0]['instance']
        env['WAYLAND_DISPLAY'] = instances[0]['wl_socket']
        break
      time.sleep(.1)
    else:
      raise RuntimeError('Isolated compositor did not start')
    time.sleep(.2)
    terminal = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-isolated-test', '--title=Titlebars — isolated verification', 'sleep', '90'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      if json.loads(ctl('clients', '-j')):
        break
      time.sleep(.1)
    else:
      raise RuntimeError('Test client did not map')

    xp = Path('/usr/lib/omarchy-windows-xp/hyprbars.so')
    sequence = [args.library, args.library]
    if xp.exists():
      sequence = [xp, args.library, xp, args.library]
    for library in sequence:
      ctl('plugin', 'load', str(library))
      time.sleep(.15)
      for _ in range(3):
        ctl('reload')
        time.sleep(.1)
        if library == args.library:
          assert not ctl('configerrors').strip(), ctl('configerrors')
        assert compositor.poll() is None
        assert client()
      ctl('plugin', 'unload', str(library))
      time.sleep(.15)
      assert not json.loads(ctl('plugin', 'list', '-j'))
    print('PASS: repeated load/reload/unload, interleaved with the XP fork', flush=True)

    # Hyprland keeps a plugin loaded after the config stops asking for it, and
    # puts its options back to their defaults, so an unconfigured bar must
    # reserve no space.
    unconfigured.touch()
    ctl('plugin', 'load', str(args.library))
    ctl('reload')
    ctl('dispatch', 'hl.dsp.window.fullscreen({ mode = "maximized", action = "set" })')
    time.sleep(.3)
    assert client()['at'][1] <= 12, client()
    capture('unconfigured-no-titlebar')
    ctl('dispatch', 'hl.dsp.window.fullscreen({ mode = "maximized", action = "unset" })')
    ctl('plugin', 'unload', str(args.library))
    unconfigured.unlink()
    time.sleep(.15)
    print('PASS: a loaded but unconfigured plugin draws no titlebars', flush=True)

    ctl('plugin', 'load', str(args.library))
    ctl('reload')
    time.sleep(.25)
    assert not ctl('configerrors').strip(), ctl('configerrors')
    capture('floating')

    # The hairline under the bar is a device pixel per whole step of scale,
    # in a color between the bar's and the title's, and the bar above it keeps
    # all of bar_height. Turned off, it leaves no row behind.
    def bar_rows(name):
      window = client()
      monitor = json.loads(ctl('monitors', '-j'))[0]
      shot = scratch / f'{name}.ppm'
      subprocess.run(['grim', '-t', 'ppm', '-o', monitor['name'], str(shot)], env=env, check=True)
      _, size, _, pixels = shot.read_bytes().split(b'\n', 3)
      width = int(size.split()[0])
      scale = monitor['scale']
      x = round((window['at'][0] - monitor['x'] + window['size'][0] / 2) * scale)
      top = round((window['at'][1] - monitor['y'] - 45) * scale)
      runs = []
      for y in range(top, round((window['at'][1] - monitor['y'] + 10) * scale)):
        color = tuple(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3])
        if runs and runs[-1][0] == color:
          runs[-1][1] += 1
        else:
          runs.append([color, 1])
      bar = next(i for i, run in enumerate(runs) if run[0] == (0x24, 0x28, 0x3b))
      return scale, runs[bar][1], runs[bar + 1:]

    monitor = json.loads(ctl('monitors', '-j'))[0]['name']
    for scale in (1, 1.25, 2):
      ctl('eval', f'hl.monitor({{ output = "{monitor}", mode = "1280x800@60", position = "0x0", scale = {scale} }})')
      ctl('dispatch', 'hl.dsp.window.resize({ x = 400, y = 200 })')
      ctl('dispatch', 'hl.dsp.window.center()')
      for precedence, separator in [(p, s) for p in ('false', 'true') for s in ('true', 'false')]:
        ctl('eval', f'hl.config({{ plugin = {{ hyprbars = {{ bar_separator = {separator}, bar_precedence_over_border = {precedence} }} }} }})')
        # The bar gives back or takes its row on the frame after the change.
        for _ in range(20):
          time.sleep(.15)
          shown, bar, below = bar_rows(f'separator-{scale}-{precedence}-{separator}')
          if abs(bar - 30 * scale) <= 1:
            break
        assert shown == scale, (shown, scale)
        assert abs(bar - 30 * scale) <= 1, (scale, precedence, separator, bar)
        line = below[0]
        faint = all(bar_c < c < text_c for c, bar_c, text_c in zip(line[0], (0x24, 0x28, 0x3b), (0xc0, 0xca, 0xf5)))
        if separator == 'true':
          assert faint and line[1] == max(1, int(scale)), (scale, precedence, line)
        else:
          assert not faint, (scale, precedence, line)
    ctl('eval', f'hl.monitor({{ output = "{monitor}", mode = "1280x800@60", position = "0x0", scale = 1 }})')
    ctl('eval', 'hl.config({ plugin = { hyprbars = { bar_separator = true, bar_precedence_over_border = false } } })')
    ctl('dispatch', 'hl.dsp.window.resize({ x = 600, y = 400 })')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.3)
    print('PASS: a hairline separates the bar from the window at every scale and border placement, and leaves no room when it is off', flush=True)

    # no_bar = "csd" keeps the bar from a window that decorates itself and
    # leaves it on one that asks the compositor to. A maximized window starts
    # under its bar, or at the top without one.
    def top_when_maximized(address):
      ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "set", window = "address:{address}" }})')
      time.sleep(.3)
      top = next(w for w in json.loads(ctl('clients', '-j')) if w['address'] == address)['at'][1]
      ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{address}" }})')
      time.sleep(.2)
      return top

    follows.touch()
    ctl('reload')
    time.sleep(.3)
    asking = client()['address']
    assert top_when_maximized(asking) > 12, 'a window asking for server-side decorations lost its bar'
    own = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-own-frame', '-o', 'csd.preferred=client', 'sleep', '30'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      framed = [w for w in json.loads(ctl('clients', '-j')) if w['class'] == 'omarchy-titlebars-own-frame']
      if framed:
        break
      time.sleep(.1)
    else:
      raise RuntimeError('Self-decorated client did not map')
    time.sleep(.3)
    assert top_when_maximized(framed[0]['address']) <= 12, 'a window drawing its own decorations got a bar'
    own.terminate()
    own.wait(timeout=5)
    follows.unlink()
    ctl('reload')
    time.sleep(.3)
    print('PASS: no_bar = "csd" follows the decorations a window asks for', flush=True)

    # The app's icon is drawn before the title only when asked for, and stays
    # visible on its own when titles are disabled. The bar pads its content
    # 7 pixels, and the icon is 18 in a 30 pixel bar.
    window = client()
    spot = (window['at'][0] + 7 + 9, window['at'][1] - 15)
    assert pixel(*spot) != (255, 0, 255), pixel(*spot)
    icons.touch()
    ctl('reload')
    time.sleep(.3)
    assert pixel(*spot) == (255, 0, 255), pixel(*spot)
    capture('app-icon')
    no_title.touch()
    ctl('reload')
    time.sleep(.3)
    assert pixel(*spot) == (255, 0, 255), pixel(*spot)
    bar_bg = (0x24, 0x28, 0x3b)
    # No title text is drawn beside the icon when bar_title_enabled is false.
    assert all(pixel(window['at'][0] + x, window['at'][1] - 15) == bar_bg for x in range(36, 160, 4))
    capture('app-icon-only')

    # An unclaimed org.omarchy.* window falls back to the omarchy icon, and a
    # window without an icon leaves the titlebar blank.
    omarchy_win = subprocess.Popen(['foot', '--app-id=org.omarchy.terminal', '--title=Omarchy', 'sleep', '30'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      matched = [w for w in json.loads(ctl('clients', '-j')) if w['class'] == 'org.omarchy.terminal']
      if matched:
        break
      time.sleep(.1)
    else:
      raise RuntimeError('Omarchy test client did not map')
    time.sleep(.3)
    ow = matched[0]
    assert pixel(ow['at'][0] + 7 + 9, ow['at'][1] - 15) == (0, 255, 255), pixel(ow['at'][0] + 7 + 9, ow['at'][1] - 15)
    capture('omarchy-icon-only')
    omarchy_win.terminate()
    omarchy_win.wait(timeout=5)

    blank_win = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-no-icon', '--title=Unnamed', 'sleep', '30'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      matched = [w for w in json.loads(ctl('clients', '-j')) if w['class'] == 'omarchy-titlebars-no-icon']
      if matched:
        break
      time.sleep(.1)
    else:
      raise RuntimeError('Blank test client did not map')
    time.sleep(.3)
    bw = matched[0]
    assert all(pixel(bw['at'][0] + x, bw['at'][1] - 15) == bar_bg for x in range(7, 160, 4))
    capture('blank-no-icon')
    blank_win.terminate()
    blank_win.wait(timeout=5)

    no_title.unlink()
    icons.unlink()
    ctl('reload')
    time.sleep(.3)
    assert pixel(*spot) != (255, 0, 255), pixel(*spot)
    print("PASS: the app's icon shows with or without titles, Omarchy windows use the omarchy icon, and iconless windows stay blank", flush=True)

    # Omarchy draws the border around the titlebar too. Hyprland measures its
    # resize band from the window's content, which puts the top of that band
    # under the titlebar, so the titlebar has to start a resize from the band
    # above it itself.
    ctl('eval', 'hl.config({ general = { extend_border_grab_area = 8 }, plugin = { hyprbars = { bar_precedence_over_border = true } } })')
    ctl('dispatch', 'hl.dsp.window.move({ x = 340, y = 260 })')
    time.sleep(.3)
    before = client()
    x = before['at'][0] + before['size'][0] // 3
    y = before['at'][1] - 30 - 2 - 4
    commands = [f'move {x} {y}', 'wait 100', 'down', 'wait 120']
    for i in range(1, 11):
      commands += [f'move {x} {y - 6 * i}', 'wait 20']
    commands += ['wait 100', 'up']
    pointer(commands)
    after = client()
    assert after['size'][1] >= before['size'][1] + 40, (before, after)
    assert after['at'][1] + after['size'][1] == before['at'][1] + before['size'][1], (before, after)
    capture('top-edge-resized')
    print('PASS: dragging just above the titlebar resizes the window from its top edge', flush=True)

    # The band reaches a few pixels into the titlebar too, so the edge is not
    # a sliver as thin as the border and grab area above it.
    edge_before = client()
    y = edge_before['at'][1] - 30 + 1
    commands = [f'move {x} {y}', 'wait 100', 'down', 'wait 120']
    for i in range(1, 11):
      commands += [f'move {x} {y - 6 * i}', 'wait 20']
    commands += ['wait 100', 'up']
    pointer(commands)
    edge_after = client()
    assert edge_after['size'][1] >= edge_before['size'][1] + 40, (edge_before, edge_after)
    assert edge_after['at'][1] + edge_after['size'][1] == edge_before['at'][1] + edge_before['size'][1], (edge_before, edge_after)
    print("PASS: dragging the titlebar's top edge resizes the window", flush=True)

    # Hyprland never points out the band, so the titlebar shows the resize
    # cursor over it. Left with the cursor for review: grim cannot say which
    # shape is showing.
    pointer([f'move {x} {edge_after["at"][1] - 30 - 4}', 'wait 200'])
    monitor = json.loads(ctl('monitors', '-j'))[0]['name']
    subprocess.run(['grim', '-c', '-o', monitor, str(args.artifacts / 'top-edge-cursor.png')], env=env, check=True)
    ctl('eval', 'hl.config({ plugin = { hyprbars = { bar_precedence_over_border = false } } })')
    ctl('dispatch', f'hl.dsp.window.resize({{ x = {before["size"][0]}, y = {before["size"][1]} }})')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.3)

    original = client()

    edge = drag_to(1, 360)
    assert edge['size'] == original['size'] and edge['fullscreen'] == 0, edge
    top = drag_to(650, 1)
    assert top['size'] == original['size'] and top['fullscreen'] == 0, top
    # Dropped with its titlebar above the top edge, the window comes back down.
    assert top['at'][1] >= 32, top
    print('PASS: real pointer titlebar drags move the window to any edge without snapping and keep its titlebar on screen', flush=True)

    window = client()
    x, y = window['at'][0] + 120, window['at'][1] - 15
    pointer([f'move {x} {y}', 'wait 450', 'down', 'up', 'wait 100', 'down', 'up'])
    assert client()['fullscreen'] == 1, client()
    capture('maximized')
    print('PASS: titlebar double-click maximize', flush=True)
    restored = drag_to(650, 220)
    assert restored['fullscreen'] == 0 and restored['size'] == original['size'], restored
    print('PASS: dragging a maximized titlebar restores its size under the pointer', flush=True)

    # Make dispatch deliberately slow, then focus another window after clicking.
    # Both double-click and button actions must keep the decoration owner.
    config.write_text(config.read_text().replace('hyprctl dispatch', 'sleep 0.6; hyprctl dispatch'))
    ctl('reload')
    first_address = client()['address']
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{first_address}" }})')
    ctl('dispatch', f'hl.dsp.window.resize({{ x = 500, y = 350, window = "address:{first_address}" }})')
    ctl('dispatch', f'hl.dsp.window.move({{ x = 60, y = 320, window = "address:{first_address}" }})')
    secondary = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-focus-race', '--title=Second window must stay unchanged', 'sleep', '90'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      windows = json.loads(ctl('clients', '-j'))
      if len(windows) == 2:
        break
      time.sleep(.1)
    assert len(windows) == 2, windows
    second_address = next(window['address'] for window in windows if window['address'] != first_address)
    ctl('dispatch', f'hl.dsp.window.move({{ x = 690, y = 320, window = "address:{second_address}" }})')
    pointer(['move 180 305', 'wait 450', 'down', 'up', 'wait 100', 'down', 'up'])
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
    time.sleep(.7)
    windows = {window['address']: window for window in json.loads(ctl('clients', '-j'))}
    assert windows[first_address]['fullscreen'] == 1 and windows[second_address]['fullscreen'] == 0, windows
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{first_address}" }})')
    ctl('dispatch', f'hl.dsp.window.move({{ x = 60, y = 320, window = "address:{first_address}" }})')
    pointer(['move 540 305', 'wait 450', 'down', 'up'])
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
    time.sleep(.7)
    remaining = json.loads(ctl('clients', '-j'))
    assert len(remaining) == 1 and remaining[0]['address'] == second_address, remaining
    print('PASS: delayed double-click and close target the clicked window after focus changes', flush=True)

    # A bar whose window loses focus before the release, as one minimized from
    # its own button does, must not keep the release armed: the next click in
    # the window would lose its release and the app would see the button held.
    # The client logs its pointer events, so the release it gets is visible.
    pressed = args.artifacts / 'release-client.log'
    released = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-release', '--title=Release must arrive', 'sleep', '90'], env=dict(env, WAYLAND_DEBUG='client'), stdout=log, stderr=pressed.open('w'))
    for _ in range(60):
      windows = json.loads(ctl('clients', '-j'))
      if len(windows) == 2:
        break
      time.sleep(.1)
    assert len(windows) == 2, windows
    third_address = next(window['address'] for window in windows if window['address'] != second_address)
    ctl('dispatch', f'hl.dsp.window.resize({{ x = 500, y = 350, window = "address:{third_address}" }})')
    ctl('dispatch', f'hl.dsp.window.move({{ x = 60, y = 320, window = "address:{third_address}" }})')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{third_address}" }})')
    time.sleep(.3)
    held = subprocess.Popen([str(scratch / 'pointer'), '1280', '800'], stdin=subprocess.PIPE, text=True, env=env)
    held.stdin.write('move 180 305\nwait 100\ndown\nwait 500\nup\nwait 100\n')
    held.stdin.close()
    time.sleep(.35)
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
    held.wait(timeout=10)
    pointer(['move 300 500', 'wait 100', 'down', 'wait 80', 'up', 'wait 400'])
    times = [int(t) for t in re.findall(r'wl_pointer#\d+\.button\(\d+, (\d+), 272, \d\)', pressed.read_text(errors='replace'))]
    assert len(times) >= 2 and times[-1] - times[-2] < 300, times
    print('PASS: a titlebar press released after focus moves away leaves the next click intact', flush=True)

    # The focused window's bar can sit under another window, and a press there
    # belongs to the window on top.
    ctl('dispatch', f'hl.dsp.window.move({{ x = 160, y = 220, window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{third_address}" }})')
    ctl('dispatch', f'hl.dsp.window.alter_zorder({{ mode = "top", window = "address:{second_address}" }})')
    time.sleep(.3)
    covered = {window['address']: window for window in json.loads(ctl('clients', '-j'))}[third_address]
    pointer(['move 300 305', 'wait 100', 'down', 'wait 80', 'move 340 345', 'wait 80', 'up'])
    windows = {window['address']: window for window in json.loads(ctl('clients', '-j'))}
    assert json.loads(ctl('activewindow', '-j'))['address'] == second_address, windows
    assert windows[third_address]['at'] == covered['at'], windows
    print('PASS: a press over a covered titlebar goes to the window on top', flush=True)
    released.terminate()
    released.wait(timeout=5)
    for _ in range(60):
      if len(json.loads(ctl('clients', '-j'))) == 1:
        break
      time.sleep(.1)

    # A workspace-scoped bar must release its reserved space as soon as a
    # window joins tiling, without waiting for a compositor config reload.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { workspace_tag = "floating-test" } } })')
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "+floating-test", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "disable", window = "address:{second_address}" }})')
    time.sleep(.3)
    tiled = client()
    assert not tiled['floating'] and tiled['at'][1] < 30, tiled
    capture('workspace-tiled-no-titlebar')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "enable", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "set", window = "address:{second_address}" }})')
    time.sleep(.3)
    assert client()['at'][1] >= 30, client()
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "-floating-test", window = "address:{second_address}" }})')
    time.sleep(.3)
    assert client()['at'][1] < 30, client()
    capture('workspace-untagged-no-titlebar')
    print('PASS: workspace-scoped titlebars release space immediately when tiled or untagged', flush=True)
  finally:
    if secondary and secondary.poll() is None:
      secondary.terminate()
      secondary.wait(timeout=5)
    if terminal and terminal.poll() is None:
      terminal.terminate()
      terminal.wait(timeout=5)
    compositor.terminate()
    try:
      compositor.wait(timeout=5)
    except subprocess.TimeoutExpired:
      compositor.kill()
      compositor.wait()
    log.close()
