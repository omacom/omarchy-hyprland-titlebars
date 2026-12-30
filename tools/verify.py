"""Verify omarchy-hyprland-titlebars lifecycle and pointer gestures in an isolated nested Hyprland.

The candidate library is only ever loaded into the disposable nested compositor,
never into the parent session.
"""
import argparse
import json
import os
import re
import socket
from pathlib import Path
import subprocess
import tempfile
import threading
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
  protocols = Path(subprocess.check_output(['pkg-config', '--variable=pkgdatadir', 'wayland-protocols'], text=True).strip())
  for xml, stem in [
    (protocols / 'stable/xdg-shell/xdg-shell.xml', 'xdg-shell-protocol'),
    (protocols / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml', 'xdg-decoration-protocol'),
  ]:
    for kind, ext in [('client-header', '.h'), ('private-code', '.c')]:
      subprocess.run(['wayland-scanner', kind, str(xml), str(scratch / f'{stem}{ext}')], check=True)
  subprocess.run([
    'cc', str(source / 'dangling-decoration.c'),
    str(scratch / 'xdg-shell-protocol.c'),
    str(scratch / 'xdg-decoration-protocol.c'),
    '-I', str(scratch), '-lwayland-client', '-o', str(scratch / 'dangling-decoration'),
  ], check=True)
  unconfigured = scratch / 'unconfigured'
  follows = scratch / 'follows'
  # A desktop entry of the test window's own, with an icon in one flat color
  # that a capture can be probed for, plus an Omarchy icon for org.omarchy.*
  # windows that have no entry of their own.
  icons = scratch / 'icons'
  no_title = scratch / 'no_title'
  shift_buttons = scratch / 'shift_buttons'
  drags = scratch / 'drags'
  drag_log = scratch / 'drag-events.log'
  images = scratch / 'images'
  # The bar's image is red over blue, and narrower than any window, so it
  # reaches both ends of the bar only when stretched.
  def flat_svg(name, fill):
    (scratch / f'{name}.svg').write_text(f'<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16"><rect width="16" height="16" fill="{fill}"/></svg>')
  for name, top, bottom in [('bar', '#ff0000', '#0000ff'), ('bar-inactive', '#800000', '#000080')]:
    (scratch / f'{name}.svg').write_text(
      f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 30"><rect width="100" height="15" fill="{top}"/><rect y="15" width="100" height="15" fill="{bottom}"/></svg>')
  for name, fill in [('close', '#00ff00'), ('close-inactive', '#008000'), ('other', '#ffff00'), ('other-hover', '#ff00ff')]:
    flat_svg(name, fill)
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
hl.config({ general = { gaps_in = 8, gaps_out = 8, border_size = 2, resize_on_border = true }, animations = { enabled = false }, input = { follow_mouse = 0 }, misc = { disable_hyprland_logo = true, disable_splash_rendering = true }, debug = { disable_logs = false, enable_stdout_logs = true } })
hl.window_rule({ name = "test-float", match = { class = ".*" }, float = true, size = { 600, 400 }, center = true })
local unconfigured = io.open("UNCONFIGURED", "r")
if unconfigured then unconfigured:close() end
local icons = io.open("ICONS", "r")
if icons then icons:close() end
local no_title = io.open("NO_TITLE", "r")
if no_title then no_title:close() end
local shift_buttons = io.open("SHIFT_BUTTONS", "r")
if shift_buttons then shift_buttons:close() end
local images = io.open("IMAGES", "r")
if images then images:close() end
if hl.plugin and hl.plugin.hyprbars and not unconfigured then
  hl.config({ plugin = { hyprbars = {
    enabled = true, bar_title_enabled = no_title == nil, bar_app_icon = icons ~= nil, bar_height = 30, bar_color = "rgb(24283b)", bar_color_inactive = "rgb(1a1b26)", col = { text = "rgb(c0caf5)" },
    button_rounding = shift_buttons and 0 or 4, bar_text_align = "left", bar_text_font = "Sans", bar_text_size = 12, bar_part_of_window = true,
    on_double_click = [[hyprctl dispatch 'hl.dsp.window.fullscreen({ mode = "maximized", action = "toggle", window = "address:%WINDOW%" })']],
  } } })
  local follows = io.open("FOLLOWS", "r")
  if follows then
    follows:close()
    hl.window_rule({ name = "test-csd", match = { class = ".*" }, ["hyprbars:no_bar"] = "csd" })
  end
  -- Every move drag, logged by handlers the config itself registers, and a
  -- drag started by a bind, as Super + drag is: the right button, since the
  -- test pointer has no keyboard.
  local drags = io.open("DRAGS", "r")
  if drags then
    drags:close()
    local function note(name)
      return function(window, x, y, tiled, from_x, from_y)
        local f = io.open("DRAG_LOG", "a")
        f:write(string.format("%s %s %.0f %.0f %s %s %s\\n", name, window and window.address or "nil", x, y, tostring(tiled), tostring(from_x), tostring(from_y)))
        f:close()
      end
    end
    hl.on("hyprbars.drag_start", note("start"))
    hl.on("hyprbars.drag_move", note("move"))
    hl.on("hyprbars.drag_end", note("end"))
    hl.bind("mouse:273", hl.dsp.window.drag(), { mouse = true })
  end
  if images then
    hl.config({ plugin = { hyprbars = { bar_image = "SCRATCH/bar.svg", bar_image_inactive = "SCRATCH/bar-inactive.svg", bar_text_plate = "rgb(00ffff)", bar_text_plate_padding = 4, col = { text_inactive = "rgb(ff00ff)" } } } })
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(ffffff)", fg_color = "rgb(000000)", size = 18, icon = "o", image = "SCRATCH/other.svg", image_hover = "SCRATCH/other-hover.svg", action = "true" })
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(ffffff)", fg_color = "rgb(000000)", size = 18, icon = "×", align = "left", image = "SCRATCH/close.svg", image_inactive = "SCRATCH/close-inactive.svg", action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']] })
  elseif shift_buttons then
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(ff0000)", fg_color = "rgb(000000)", size = 20, icon = "", action = "true" })
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(0000ff)", fg_color = "rgb(00ff00)", size = 20, icon = "-", shape = "minimize", action = "true" })
  else
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(f7768e)", fg_color = "rgb(1a1b26)", size = 18, icon = "×", action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']] })
  end
end
'''.replace('UNCONFIGURED', str(unconfigured)).replace('FOLLOWS', str(follows)).replace('ICONS', str(icons)).replace('NO_TITLE', str(no_title)).replace('SHIFT_BUTTONS', str(shift_buttons)).replace('IMAGES', str(images)).replace('SCRATCH', str(scratch)).replace('DRAGS', str(drags)).replace('DRAG_LOG', str(drag_log)))
  parent_instances = json.loads(subprocess.check_output(['hyprctl', 'instances', '-j'], text=True))
  if len(parent_instances) != 1:
    raise RuntimeError('Verification expects exactly one parent compositor')
  parent_signature = parent_instances[0]['instance']
  parent_display = str(Path(os.environ['XDG_RUNTIME_DIR']) / parent_instances[0]['wl_socket'])
  env = dict(os.environ, XDG_RUNTIME_DIR=str(scratch), AQ_BACKEND='wayland', WAYLAND_DISPLAY=parent_display, HYPRLAND_NO_SD_NOTIFY='1', HYPRLAND_NO_SD_VARS='1', XDG_DATA_HOME=str(data))
  env.pop('HYPRLAND_INSTANCE_SIGNATURE', None)
  log = (args.artifacts / 'compositor.log').open('w')
  compositor = subprocess.Popen(['Hyprland', '--config', str(config)], env=env, stdout=log, stderr=log)
  children = []

  def spawn_client(argv, **kwargs):
    kwargs.setdefault('env', env)
    kwargs.setdefault('stdout', log)
    kwargs.setdefault('stderr', log)
    proc = subprocess.Popen(argv, **kwargs)
    children.append(proc)
    return proc

  def stop_client(proc):
    if proc.poll() is None:
      proc.terminate()
      try:
        proc.wait(timeout=5)
      except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
    if proc in children:
      children.remove(proc)

  def wait_for(predicate, message, timeout=6.0, interval=0.05):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
      value = predicate()
      if value:
        return value
      time.sleep(interval)
    raise RuntimeError(message)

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

  def clients():
    return json.loads(ctl('clients', '-j'))

  def client():
    return clients()[0]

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

  # Parse a raw P6 PPM region capture into raw RGB bytes.
  def capture_ppm(x, y, w, h):
    probe = scratch / 'probe.ppm'
    subprocess.run(['grim', '-t', 'ppm', '-g', f'{x},{y} {w}x{h}', str(probe)], env=env, check=True)
    raw = probe.read_bytes()
    idx, header = 0, 0
    while header < 3:
      nl = raw.index(b'\n', idx)
      if not raw[idx:nl].startswith(b'#'):
        header += 1
      idx = nl + 1
    return raw[idx:]

  # The color of one pixel of the nested screen.
  def pixel(x, y):
    rgb = capture_ppm(x, y, 1, 1)
    return (rgb[0], rgb[1], rgb[2])

  def capture(name):
    monitor = json.loads(ctl('monitors', '-j'))[0]['name']
    subprocess.run(['grim', '-o', monitor, str(args.artifacts / f'{name}.png')], env=env, check=True)

  def count_reloads_during(fn):
    sock_path = scratch / 'hypr' / env['HYPRLAND_INSTANCE_SIGNATURE'] / '.socket2.sock'
    events = []
    stop = threading.Event()
    ready = threading.Event()
    def reader():
      with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.connect(str(sock_path))
        s.settimeout(0.1)
        ready.set()
        buf = b''
        while not stop.is_set():
          try:
            chunk = s.recv(4096)
            if not chunk:
              break
            buf += chunk
            while b'\n' in buf:
              line, buf = buf.split(b'\n', 1)
              events.append(line.decode(errors='replace'))
          except socket.timeout:
            pass
    t = threading.Thread(target=reader, daemon=True)
    t.start()
    assert ready.wait(timeout=2), "socket2 listener did not become ready"
    fn()
    time.sleep(.35)
    stop.set()
    t.join(timeout=2)
    return sum(1 for e in events if e.startswith('configreloaded>>'))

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
    spawn_client(['foot', '--app-id=omarchy-titlebars-isolated-test', '--title=Titlebars — isolated verification', 'sleep', '90'])
    wait_for(clients, 'Test client did not map')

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
    suffix = ', interleaved with the XP fork' if xp.exists() else ''
    alias = scratch / 'alias-titlebars.so'
    alias.symlink_to(args.library)
    ctl('plugin', 'load', str(args.library))
    subprocess.run(['hyprctl', 'plugin', 'load', str(alias)], env=env, capture_output=True, text=True, timeout=5)
    assert compositor.poll() is None
    ctl('plugin', 'load', str(args.library))
    assert any(p['name'] == 'hyprbars' for p in json.loads(ctl('plugin', 'list', '-j')))
    ctl('plugin', 'unload', str(args.library))
    ctl('plugin', 'load', str(args.library))
    assert any(p['name'] == 'hyprbars' for p in json.loads(ctl('plugin', 'list', '-j')))
    ctl('plugin', 'unload', str(args.library))
    print(f'PASS: repeated load/reload/unload{suffix} (including alias load recovery)', flush=True)

    # Hyprland keeps a plugin loaded after the config stops asking for it, and
    # puts its options back to their defaults, so an unconfigured bar must
    # reserve no space.
    unconfigured.touch()
    ctl('plugin', 'load', str(args.library))
    ctl('reload')
    ctl('dispatch', 'hl.dsp.window.fullscreen({ mode = "maximized", action = "set" })')
    wait_for(lambda: client()['fullscreen'] == 1, 'Window did not maximize')
    assert client()['at'][1] <= 12, client()
    capture('unconfigured-no-titlebar')
    ctl('dispatch', 'hl.dsp.window.fullscreen({ mode = "maximized", action = "unset" })')
    ctl('plugin', 'unload', str(args.library))
    unconfigured.unlink()
    time.sleep(.15)
    print('PASS: a loaded but unconfigured plugin draws no titlebars', flush=True)

    # A single plugin load must trigger only one config reload, and a Lua
    # syntax error during hyprctl reload must preserve existing buttons.
    reloads = count_reloads_during(lambda: ctl('plugin', 'load', str(args.library)))
    assert reloads == 1, f'expected 1 configreloaded event on plugin load, got {reloads}'
    assert not ctl('configerrors').strip(), ctl('configerrors')
    capture('floating')
    w = client()
    btn_x, btn_y = w['at'][0] + w['size'][0] - 7 - 18, w['at'][1] - 24
    btn_bg = (0xf7, 0x76, 0x8e)
    def has_close_button():
      raw = capture_ppm(btn_x, btn_y, 18, 18)
      return any((raw[i], raw[i + 1], raw[i + 2]) == btn_bg for i in range(0, len(raw), 3))
    assert has_close_button(), 'close button not rendered before syntax-error reload'
    saved_config = config.read_text()
    try:
      config.write_text(saved_config + '\nsyntax error {{{\n')
      subprocess.run(['hyprctl', 'reload'], env=env, capture_output=True, text=True, timeout=5)
      wait_for(lambda: ctl('configerrors').strip(), 'Syntax-error reload did not report configerrors')
      assert compositor.poll() is None
      assert has_close_button(), 'titlebar buttons vanished after Lua syntax error on reload'
    finally:
      config.write_text(saved_config)
      ctl('reload')
      time.sleep(.2)
    print('PASS: single plugin load reloads once and reload syntax errors preserve titlebar buttons', flush=True)

    # no_bar = "csd" keeps the bar from a window that decorates itself and
    # leaves it on one that asks the compositor to. A maximized window starts
    # under its bar, or at the top without one.
    def top_when_maximized(address):
      ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "set", window = "address:{address}" }})')
      wait_for(lambda: next(w for w in clients() if w['address'] == address)['fullscreen'] == 1, 'Window did not maximize')
      time.sleep(.1)
      top = next(w for w in clients() if w['address'] == address)['at'][1]
      ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{address}" }})')
      wait_for(lambda: next(w for w in clients() if w['address'] == address)['fullscreen'] == 0, 'Window did not unmaximize')
      return top

    follows.touch()
    ctl('reload')
    time.sleep(.25)
    asking = client()['address']
    assert top_when_maximized(asking) > 12, 'a window asking for server-side decorations lost its bar'
    own = spawn_client(['foot', '--app-id=omarchy-titlebars-own-frame', '-o', 'csd.preferred=client', 'sleep', '30'])
    framed = wait_for(lambda: [w for w in clients() if w['class'] == 'omarchy-titlebars-own-frame'], 'Self-decorated client did not map')
    time.sleep(.25)
    assert top_when_maximized(framed[0]['address']) <= 12, 'a window drawing its own decorations got a bar'
    stop_client(own)
    wait_for(lambda: len(clients()) == 1, 'Self-decorated client did not unmap')
    # A client that destroys its xdg_toplevel before its decoration object
    # (or dies mid-teardown during wl_client_destroy) leaves a stale key in
    # Hyprland's xdg-decoration table while onUnmap refreshes decorations.
    subprocess.run([str(scratch / 'dangling-decoration')], env=env, check=True, timeout=10)
    time.sleep(.2)
    assert compositor.poll() is None, 'compositor crashed when toplevel was destroyed before its decoration'
    assert client()
    follows.unlink()
    ctl('reload')
    time.sleep(.25)
    print('PASS: no_bar = "csd" follows the decorations a window asks for and survives out-of-order teardown', flush=True)

    # The app's icon is drawn before the title only when asked for, and stays
    # visible on its own when titles are disabled. The bar pads its content
    # 7 pixels, and the icon is 18 in a 30 pixel bar.
    window = client()
    spot = (window['at'][0] + 7 + 9, window['at'][1] - 15)
    assert pixel(*spot) != (255, 0, 255), pixel(*spot)
    icons.touch()
    ctl('reload')
    time.sleep(.25)
    assert pixel(*spot) == (255, 0, 255), pixel(*spot)
    capture('app-icon')
    no_title.touch()
    ctl('reload')
    time.sleep(.25)
    assert pixel(*spot) == (255, 0, 255), pixel(*spot)
    bar_bg = (0x24, 0x28, 0x3b)
    # No title text is drawn beside the icon when bar_title_enabled is false.
    assert all(pixel(window['at'][0] + x, window['at'][1] - 15) == bar_bg for x in range(36, 160, 4))
    capture('app-icon-only')

    # An unclaimed org.omarchy.* window falls back to the omarchy icon, and a
    # window without an icon leaves the titlebar blank.
    omarchy_win = spawn_client(['foot', '--app-id=org.omarchy.terminal', '--title=Omarchy', 'sleep', '30'])
    ow = wait_for(lambda: [w for w in clients() if w['class'] == 'org.omarchy.terminal'], 'Omarchy test client did not map')[0]
    time.sleep(.25)
    assert pixel(ow['at'][0] + 7 + 9, ow['at'][1] - 15) == (0, 255, 255), pixel(ow['at'][0] + 7 + 9, ow['at'][1] - 15)
    capture('omarchy-icon-only')
    stop_client(omarchy_win)

    blank_win = spawn_client(['foot', '--app-id=omarchy-titlebars-no-icon', '--title=Unnamed', 'sleep', '30'])
    bw = wait_for(lambda: [w for w in clients() if w['class'] == 'omarchy-titlebars-no-icon'], 'Blank test client did not map')[0]
    time.sleep(.25)
    assert all(pixel(bw['at'][0] + x, bw['at'][1] - 15) == bar_bg for x in range(7, 160, 4))
    capture('blank-no-icon')
    stop_client(blank_win)

    # A FIFO in applications/ must not hang the compositor, client app_id must
    # resolve strictly inside icon directories, and "org.omarchy." must fall back
    # to the omarchy icon rather than matching an unrelated desktop entry.
    fifo = data / 'applications' / 'oht-fifo.desktop'
    os.mkfifo(fifo)
    try:
      ctl('reload')
      time.sleep(.2)
      assert client()
    finally:
      fifo.unlink(missing_ok=True)
    outside = scratch / 'outside-icon.svg'
    outside.write_text('<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect width="64" height="64" fill="#00ff00"/></svg>')
    for bad_id in [str(outside), f'../../../../../../..{str(outside).removesuffix(".svg")}', f'org.omarchy.{outside}']:
      p = spawn_client(['foot', f'--app-id={bad_id}', '--title=IconPath', 'sleep', '30'])
      w = wait_for(lambda bid=bad_id: [c for c in clients() if c['class'] == bid], f'{bad_id} did not map')[0]
      time.sleep(.25)
      got = pixel(w['at'][0] + 7 + 9, w['at'][1] - 15)
      assert got != (0, 255, 0), f'app_id {bad_id!r} resolved icon outside icon dirs: {got}'
      stop_client(p)
      wait_for(lambda bid=bad_id: all(c['class'] != bid for c in clients()), f'{bad_id} did not unmap')
    dot_win = spawn_client(['foot', '--app-id=org.omarchy.', '--title=EmptySuffix', 'sleep', '30'])
    dw = wait_for(lambda: [c for c in clients() if c['class'] == 'org.omarchy.'], 'org.omarchy. did not map')[0]
    time.sleep(.25)
    assert pixel(dw['at'][0] + 7 + 9, dw['at'][1] - 15) == (0, 255, 255), pixel(dw['at'][0] + 7 + 9, dw['at'][1] - 15)
    stop_client(dot_win)
    wait_for(lambda: len(clients()) == 1, 'org.omarchy. did not unmap')

    no_title.unlink()
    icons.unlink()
    ctl('reload')
    time.sleep(.25)
    assert pixel(*spot) != (255, 0, 255), pixel(*spot)
    print("PASS: app icons resolve within icon dirs, skip non-regular desktop files, and fall back on empty org.omarchy suffix", flush=True)

    # Omarchy draws the border around the titlebar too. Hyprland measures its
    # resize band from the window's content, which puts the top of that band
    # under the titlebar, so the titlebar has to start a resize from the band
    # above it itself. Dragging top_side diagonally must only change height.
    ctl('eval', 'hl.config({ general = { extend_border_grab_area = 8 }, plugin = { hyprbars = { bar_precedence_over_border = true } } })')
    ctl('dispatch', 'hl.dsp.window.move({ x = 340, y = 260 })')
    time.sleep(.25)
    before = client()
    x = before['at'][0] + before['size'][0] // 3
    y = before['at'][1] - 30 - 2 - 4
    commands = [f'move {x} {y}', 'wait 100', 'down', 'wait 120']
    for i in range(1, 11):
      commands += [f'move {x - 6 * i} {y - 6 * i}', 'wait 20']
    commands += ['wait 100', 'up']
    pointer(commands)
    after = client()
    assert after['size'][0] == before['size'][0], (before, after)
    assert after['size'][1] >= before['size'][1] + 40, (before, after)
    assert after['at'][1] + after['size'][1] == before['at'][1] + before['size'][1], (before, after)
    capture('top-edge-resized')
    print('PASS: dragging just above the titlebar resizes vertically from top_side without changing width', flush=True)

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
    time.sleep(.25)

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
    wait_for(lambda: client()['fullscreen'] == 1, 'Double-click did not maximize')
    capture('maximized')
    print('PASS: titlebar double-click maximize', flush=True)
    restored = drag_to(650, 220)
    assert restored['fullscreen'] == 0 and restored['size'] == original['size'], restored
    print('PASS: dragging a maximized titlebar restores its size under the pointer', flush=True)

    # Omarchy's window snapping hears every move drag through hyprbars.drag_*.
    # The handlers are the config's own, registered while it reloads: Hyprland
    # gives Lua a new event handler then, and the plugin's events have to
    # reach it.
    drags.touch()
    ctl('reload')
    time.sleep(.2)
    assert not ctl('configerrors').strip(), ctl('configerrors')

    # The events of one drag: a start, moves, and one end, in that order.
    def drag_events(action):
      drag_log.unlink(missing_ok=True)
      result = action()
      def ended():
        lines = [line.split() for line in drag_log.read_text().splitlines()] if drag_log.exists() else []
        return lines if lines and lines[-1][0] == 'end' else None
      events = wait_for(ended, 'No hyprbars.drag_end')
      time.sleep(.2)
      events = ended()
      kinds = [event[0] for event in events]
      assert kinds[0] == 'start' and kinds.count('start') == 1 and kinds.count('end') == 1 and 'move' in kinds, kinds
      # Every motion says where the drag began, as drag_start did.
      assert all(event[5:7] == events[0][5:7] for event in events if event[0] == 'move'), events
      return events, result

    # Where drag_start says the window was picked up.
    def picked_up(events):
      return [round(float(value)) for value in events[0][5:7]]

    # Pressed inside the window with the right button, which the config binds
    # to a window drag: a drag no titlebar is part of, as Super + drag is.
    def bind_drag_to(x, y, hold=None):
      window = client()
      start_x, start_y = window['at'][0] + window['size'][0] // 2, window['at'][1] + window['size'][1] // 2
      commands = [f'move {start_x} {start_y}', 'wait 100', 'down 273', 'wait 120']
      for i in range(1, 21):
        commands += [f'move {round(start_x + (x - start_x) * i / 20)} {round(start_y + (y - start_y) * i / 20)}', 'wait 20']
      if hold:
        held = spawn_client([str(scratch / 'pointer'), '1280', '800'], stdin=subprocess.PIPE, text=True)
        held.stdin.write('\n'.join(commands + ['wait 1500', 'up 273', 'wait 100']) + '\n')
        held.stdin.close()
        time.sleep(1.2)
        hold()
        assert held.wait(timeout=10) == 0, 'pointer helper failed'
        stop_client(held)
      else:
        pointer(commands + ['wait 100', 'up 273'])
      return clients()

    def restore_tags(window):
      return [tag for tag in window.get('tags', []) if tag.startswith('snap-restore:')]

    # Hyprland has moved the window by the first motion when it reports it:
    # drag_start still names the place the window lay in before.
    before = client()
    events, dragged = drag_events(lambda: drag_to(500, 300))
    assert all(event[1] == dragged['address'] and event[4] == 'false' for event in events), events
    assert picked_up(events) == before['at'], (events[0], before['at'])
    last_move = [event for event in events if event[0] == 'move'][-1]
    assert abs(int(last_move[2]) - 500) <= 2 and abs(int(last_move[3]) - 300) <= 2, last_move

    before = client()
    events, after = drag_events(lambda: bind_drag_to(700, 500))
    assert all(event[1] == before['address'] and event[4] == 'false' for event in events), events
    assert after[0]['at'] != before['at'] and after[0]['size'] == before['size'], (before, after)
    assert picked_up(events) == before['at'], (events[0], before['at'])

    # A tiled window is floated only while it is dragged: its events say so,
    # and it gets no size back, whatever tag it carries.
    ctl('dispatch', 'hl.dsp.window.tag({ tag = "+snap-restore:320x240/1x1" })')
    ctl('dispatch', 'hl.dsp.window.float({ action = "disable" })')
    wait_for(lambda: not client()['floating'], 'Window did not tile')
    time.sleep(.2)
    events, after = drag_events(lambda: bind_drag_to(640, 420))
    assert all(event[4] == 'true' for event in events), events
    assert not after[0]['floating'] and restore_tags(after[0]), after
    ctl('dispatch', 'hl.dsp.window.tag({ tag = "-snap-restore:320x240/1x1" })')
    ctl('dispatch', 'hl.dsp.window.float({ action = "enable" })')
    ctl('dispatch', f'hl.dsp.window.resize({{ x = {original["size"][0]}, y = {original["size"][1]} }})')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.25)

    extents_log = scratch / 'extents.log'
    ctl('eval', f'''
      local w = hl.get_active_window()
      local e, l = hl.plugin.hyprbars.extents(w), hl.plugin.hyprbars.limits(w)
      local f = io.open("{extents_log}", "w")
      f:write(string.format("%d %d %d %d %s %s", e.left, e.top, e.right, e.bottom, tostring(l.max and l.max.x), tostring(l.max and l.max.y)))
      f:close()
    ''')
    left, top_extent, right, bottom, max_x, max_y = wait_for(extents_log.exists, 'extents() wrote nothing') and extents_log.read_text().split()
    assert int(top_extent) >= 30 + int(left) and int(left) == int(right) == int(bottom) > 0, extents_log.read_text()
    assert max_x == max_y == 'nil', extents_log.read_text()

    # Neither function may take Hyprland down over an argument that is no
    # window: no window gives nil, another type a config error.
    for bad in ('', 'nil', '"address:0xdead"', '{}', 'true', '1e309', 'function() end', 'hl.get_monitors()[1]', 'io.stdout'):
      answer = scratch / 'bad-argument.log'
      answer.unlink(missing_ok=True)
      subprocess.run(['hyprctl', 'eval', f'''
        local e, l = hl.plugin.hyprbars.extents({bad}), hl.plugin.hyprbars.limits({bad})
        local f = io.open("{answer}", "w")
        f:write(tostring(e) .. " " .. tostring(l))
        f:close()
      '''], env=env, capture_output=True, text=True, timeout=5)
      time.sleep(.1)
      assert compositor.poll() is None and client(), f'extents/limits({bad}) took Hyprland down'
      assert not answer.exists() or answer.read_text() == 'nil nil', (bad, answer.read_text())

    # A window tagged snap-restore:WxH/SWxSH gets WxH back on pickup, unless
    # it is no longer SWxSH: resized since, it keeps its size. Either way the
    # tag goes.
    window = client()
    w, h = window['size']
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "+snap-restore:320x240/{w + 40}x{h}" }})')
    time.sleep(.1)
    assert restore_tags(client()), client()
    kept = drag_to(600, 380)
    assert kept['size'] == [w, h] and not restore_tags(kept), kept
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "+snap-restore:320x240/{w}x{h}" }})')
    time.sleep(.1)
    events, picked = drag_events(lambda: drag_to(640, 400))
    assert picked['size'] == [320, 240] and not restore_tags(picked), picked
    # It was picked up where it got its size back: the pointer carried it from
    # there to where it lies.
    carried = [picked_up(events)[i] + int(events[-1][2 + i]) - int(events[0][2 + i]) for i in (0, 1)]
    assert all(abs(carried[i] - picked['at'][i]) <= 1 for i in (0, 1)), (events[0], events[-1], picked['at'])
    ctl('dispatch', f'hl.dsp.window.resize({{ x = {original["size"][0]}, y = {original["size"][1]} }})')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.25)

    # A drag whose window closes under it still ends, once, and names it.
    first = client()['address']
    closing = spawn_client(['foot', '--app-id=omarchy-titlebars-closing', '--title=Closes while dragged', 'sleep', '90'])
    windows = wait_for(lambda: clients() if len(clients()) == 2 else None, 'Window to close did not map')
    closing_address = next(window['address'] for window in windows if window['address'] != first)
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{closing_address}" }})')
    time.sleep(.2)
    def drag_closing():
      window = next(window for window in clients() if window['address'] == closing_address)
      x, y = window['at'][0] + 200, window['at'][1] - 15
      held = spawn_client([str(scratch / 'pointer'), '1280', '800'], stdin=subprocess.PIPE, text=True)
      held.stdin.write('\n'.join([f'move {x} {y}', 'wait 100', 'down', 'wait 120', f'move {x + 40} {y + 30}', 'wait 40', f'move {x + 80} {y + 60}', 'wait 40', f'move {x + 120} {y + 90}', 'wait 1200', 'up', 'wait 100']) + '\n')
      held.stdin.close()
      time.sleep(.8)
      stop_client(closing)
      assert held.wait(timeout=10) == 0, 'pointer helper failed'
      stop_client(held)
    events, _ = drag_events(drag_closing)
    assert all(event[1] == closing_address for event in events), events
    wait_for(lambda: len(clients()) == 1, 'Closed window did not unmap')

    # So does one the plugin is unloaded under.
    events, _ = drag_events(lambda: bind_drag_to(700, 500, hold=lambda: ctl('plugin', 'unload', str(args.library))))
    assert events[-1][1] == first, events
    ctl('plugin', 'load', str(args.library))
    time.sleep(.3)
    assert not ctl('configerrors').strip(), ctl('configerrors')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.25)
    events, _ = drag_events(lambda: drag_to(500, 300))
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.25)

    # Handing the events over is silent: Hyprland logs an error for an event
    # its Lua handler is given twice.
    noise = [line for line in (args.artifacts / 'compositor.log').read_text(errors='replace').splitlines() if 'plugin event for lua' in line]
    assert not noise, noise
    print('PASS: every move drag reaches Lua as hyprbars.drag_* and ends once, extents and limits answer, and a snap-restore tag gives its size back on pickup', flush=True)

    # A triple-click must fire on_double_click once, not twice.
    triple_log = scratch / 'triple-click.log'
    ctl('eval', f'hl.config({{ plugin = {{ hyprbars = {{ on_double_click = "echo x >> {triple_log}" }} }} }})')
    window = client()
    x, y = window['at'][0] + 120, window['at'][1] - 15
    pointer([f'move {x} {y}', 'wait 450', 'down', 'up', 'wait 80', 'down', 'up', 'wait 80', 'down', 'up'])
    wait_for(triple_log.exists, 'Triple-click did not fire on_double_click')
    time.sleep(.2)
    triple_count = len(triple_log.read_text().splitlines())
    assert triple_count == 1, f'triple-click fired on_double_click {triple_count} times'
    ctl('reload')

    # Clicking the gap to the left of a right-aligned button must not trigger it,
    # and clipped buttons on narrow windows must not remain clickable.
    window = client()
    gap_x = window['at'][0] + window['size'][0] - 7 - 18 - 3
    pointer([f'move {gap_x} {window["at"][1] - 15}', 'wait 80', 'down', 'wait 50', 'up'])
    time.sleep(.2)
    assert len(clients()) == 1, 'clicking the gap left of the close button closed the window'
    clipped_marker = scratch / 'clipped-btn'
    ctl('eval', f'hl.plugin.hyprbars.add_button({{ bg_color = "rgb(00ff00)", fg_color = "rgb(ffffff)", size = 18, icon = "2", action = "touch {clipped_marker}" }})')
    ctl('dispatch', 'hl.dsp.window.resize({ x = 50, y = 200 })')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.25)
    narrow = client()
    pointer([f'move {narrow["at"][0] + 10} {narrow["at"][1] - 15}', 'wait 80', 'down', 'wait 50', 'up'])
    time.sleep(.25)
    assert not clipped_marker.exists(), 'clicking an empty bar area fired a clipped button'
    ctl('dispatch', 'hl.dsp.window.resize({ x = 600, y = 400 })')
    ctl('dispatch', 'hl.dsp.window.center()')

    # An iconless button must not shift the next button's icon into its box.
    shift_buttons.touch()
    ctl('reload')
    time.sleep(.25)
    window = client()
    bar_raw = capture_ppm(window['at'][0], window['at'][1] - 30, window['size'][0], 30)
    green_xs = [
      px_x for px_y in range(30) for px_x in range(window['size'][0])
      if (lambda o: bar_raw[o + 1] > 200 and bar_raw[o] < 50 and bar_raw[o + 2] < 50)((px_y * window['size'][0] + px_x) * 3)
    ]
    btn0_left = window['size'][0] - 7 - 20
    assert green_xs and max(green_xs) < btn0_left, f'button 1 icon shifted onto button 0: green_xs=[{min(green_xs) if green_xs else -1}..{max(green_xs) if green_xs else -1}], btn0_left={btn0_left}'
    shift_buttons.unlink()
    ctl('reload')
    time.sleep(.2)

    # bar_blur + rounding must keep the stencil cutout intact so the bar does
    # not bleed its ROUNDING*3 extension behind translucent windows.
    ctl('eval', 'hl.config({ decoration = { rounding = 10, active_opacity = 0.3, blur = { enabled = true } }, plugin = { hyprbars = { bar_blur = true, bar_color = "rgba(ff000088)" } } })')
    time.sleep(.25)
    window = client()
    top_rgb = pixel(window['at'][0] + 250, window['at'][1] + 10)
    mid_rgb = pixel(window['at'][0] + 250, window['at'][1] + 100)
    assert abs(top_rgb[0] - mid_rgb[0]) <= 5, f'bar_blur + rounding bled into window content: top={top_rgb} mid={mid_rgb}'
    ctl('reload')
    time.sleep(.2)
    print('PASS: triple-click, button hitboxes, icon alignment, and bar_blur stencil cutout hold', flush=True)

    # Images stand in for the bar's color and a button's face and icon, follow
    # focus and hover, and a button on the other side is hit where it is drawn.
    images.touch()
    ctl('reload')
    time.sleep(.25)
    assert not ctl('configerrors').strip(), ctl('configerrors')
    kept = client()['address']
    ctl('dispatch', f'hl.dsp.window.move({{ x = 40, y = 60, window = "address:{kept}" }})')
    imaged = spawn_client(['foot', '--app-id=omarchy-titlebars-images', '--title=Images', 'sleep', '60'])
    doomed = wait_for(lambda: [w for w in clients() if w['address'] != kept], 'Image test client did not map')[0]['address']
    ctl('dispatch', f'hl.dsp.window.move({{ x = 660, y = 380, window = "address:{doomed}" }})')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{kept}" }})')
    pointer(['move 640 780', 'wait 100'])
    time.sleep(.25)

    def bar_probe(address, x, y):
      window = next(w for w in clients() if w['address'] == address)
      return pixel(window['at'][0] + (x if x >= 0 else window['size'][0] + x), window['at'][1] - 30 + y)

    def expect(address, spots):
      for x, y, color in spots:
        got = bar_probe(address, x, y)
        assert got == color, f'bar pixel {x},{y}: expected {color}, got {got}'

    # Both ends of the bar, the left button, the right one, and the title's
    # plate, which starts 4 pixels before the title: 7 of bar padding, then the
    # left button with 5 on either side.
    expect(kept, [(2, 4, (255, 0, 0)), (-3, 4, (255, 0, 0)), (2, 26, (0, 0, 255)), (-3, 26, (0, 0, 255)),
                  (16, 15, (0, 255, 0)), (-16, 15, (255, 255, 0)), (33, 15, (0, 255, 255)), (28, 10, (255, 0, 0))])
    expect(doomed, [(2, 4, (128, 0, 0)), (-3, 26, (0, 0, 128)), (16, 15, (0, 128, 0)), (-16, 15, (255, 255, 0))])
    # Only an unfocused title is magenta; its plate and the focused color are both high in green.
    def magenta_title(address):
      window = next(w for w in clients() if w['address'] == address)
      rgb = capture_ppm(window['at'][0] + 33, window['at'][1] - 24, 60, 18)
      return any(rgb[i] > 200 and rgb[i + 1] < 80 and rgb[i + 2] > 200 for i in range(0, len(rgb) - 2, 3))

    assert magenta_title(doomed), 'col.text_inactive did not color the title of the window without focus'
    assert not magenta_title(kept), 'col.text_inactive colored the title of the focused window'
    capture('images')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{doomed}" }})')
    time.sleep(.25)
    expect(kept, [(2, 4, (128, 0, 0)), (16, 15, (0, 128, 0))])
    expect(doomed, [(2, 4, (255, 0, 0)), (16, 15, (0, 255, 0))])
    assert magenta_title(kept) and not magenta_title(doomed), 'The title color did not follow focus'

    window = next(w for w in clients() if w['address'] == kept)
    pointer([f'move {window["at"][0] + window["size"][0] - 16} {window["at"][1] - 15}', 'wait 150'])
    expect(kept, [(-16, 15, (255, 0, 255))])
    pointer(['move 640 780', 'wait 100'])
    expect(kept, [(-16, 15, (255, 255, 0))])

    # An image that won't load leaves the drawing there would be without it.
    ctl('eval', f'hl.config({{ plugin = {{ hyprbars = {{ bar_image = "{scratch}/missing.svg", bar_image_inactive = "" }} }} }})')
    ctl('eval', f'hl.plugin.hyprbars.add_button({{ bg_color = "rgb(ff8000)", fg_color = "rgb(000000)", size = 18, icon = "", image = "{scratch}/missing.svg", action = "true" }})')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{kept}" }})')
    time.sleep(.25)
    expect(kept, [(2, 4, (0x24, 0x28, 0x3b)), (-39, 15, (255, 128, 0))])
    for bad in ('align = "middle"', 'image = 5'):
      res = subprocess.run(
        ['hyprctl', 'eval', f'hl.plugin.hyprbars.add_button({{ bg_color = "rgb(ff0000)", fg_color = "rgb(ffffff)", size = 18, icon = "x", action = "true", {bad} }})'],
        env=env, capture_output=True, text=True, timeout=5,
      )
      assert res.returncode != 0, f'add_button accepted {bad}: {res.stdout!r}'
    ctl('eval', f'hl.config({{ decoration = {{ rounding = 10 }}, plugin = {{ hyprbars = {{ bar_image = "{scratch}/bar.svg" }} }} }})')
    time.sleep(.25)
    capture('images-rounded')
    # With no border between them, the window's corners run square up to the
    # bar, in its own color and as solid as the rest of it.
    for opacity in 1, .5:
        ctl('eval', f'hl.config({{ general = {{ border_size = 0 }}, decoration = {{ active_opacity = {opacity}, shadow = {{ enabled = false }} }} }})')
        time.sleep(.5)
        corner, inside = bar_probe(kept, 1, 31), bar_probe(kept, 60, 45)
        assert all(abs(c - i) <= 3 for c, i in zip(corner, inside)), f'the bar showed behind the window corner at opacity {opacity}: {corner}, not {inside}'
    ctl('eval', 'hl.config({ general = { border_size = 2 }, decoration = { active_opacity = 1, shadow = { enabled = true } } })')
    # Of a see-through window, the image is as solid as the window is, with no
    # bar color showing through it.
    ctl('eval', 'hl.config({ decoration = { rounding = 0, active_opacity = 0.5 }, plugin = { hyprbars = { bar_color = "rgb(ffffff)" } } })')
    time.sleep(.25)
    got, behind = bar_probe(kept, 2, 4), pixel(5, 5)
    want = [(c + b) / 2 for c, b in zip((255, 0, 0), behind)]
    assert all(abs(g - w) <= 12 for g, w in zip(got, want)), f'bar image at half opacity over {behind}: expected about {want}, got {got}'
    ctl('reload')
    time.sleep(.25)

    # Pressed on the window without focus: it closes, and the focused one stays.
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{kept}" }})')
    window = next(w for w in clients() if w['address'] == doomed)
    pointer([f'move {window["at"][0] + 16} {window["at"][1] - 15}', 'wait 450', 'down', 'wait 50', 'up'])
    wait_for(lambda: [w['address'] for w in clients()] == [kept], 'Left image button did not close the window it was pressed on')
    stop_client(imaged)
    images.unlink()
    ctl('reload')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.2)
    print('PASS: bar and button images draw, follow focus and hover, fall back when missing, and a left-aligned one closes its own window', flush=True)

    # A frame wraps the window and its bar. Its image is 48 pixels cut 12 in:
    # red corners, and edges that turn from green to blue halfway along, so a
    # whole number of repeats starts green and ends blue. Unfocused, it is gray.
    (scratch / 'frame.svg').write_text(
      '<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48"><rect width="48" height="48" fill="#ff0000"/>'
      '<path d="M12 0h12v48h-12zM0 12h48v12h-48z" fill="#00ff00"/><path d="M24 0h12v48h-12zM0 24h48v12h-48z" fill="#0000ff"/>'
      '<path d="M0 0h12v12h-12zM36 0h12v12h-12zM0 36h12v12h-12zM36 36h12v12h-12z" fill="#ff0000"/></svg>')
    (scratch / 'frame-inactive.svg').write_text('<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48"><rect width="48" height="48" fill="#808080"/></svg>')
    kept = client()['address']
    def by_address(address):
      return next(w for w in clients() if w['address'] == address)
    def frame_probe(address, corner_x, corner_y):
      window = by_address(address)
      left, top = window['at'][0] - 12, window['at'][1] - 30 - 12
      width, height = window['size'][0] + 24, window['size'][1] + 30 + 24
      return pixel(left + (corner_x if corner_x >= 0 else width + corner_x), top + (corner_y if corner_y >= 0 else height + corner_y))
    def frame_config(image, more=''):
      ctl('eval', f'hl.config({{ general = {{ border_size = 0 }}, plugin = {{ hyprbars = {{ frame_image = "{image}", frame_image_inactive = "{scratch}/frame-inactive.svg", frame_size = 12, frame_slice = 12, frame_repeat = 24 }} }} {more} }})')
      time.sleep(.25)
    def maximized_top():
      ctl('dispatch', 'hl.dsp.window.fullscreen({ mode = "maximized", action = "set" })')
      wait_for(lambda: client()['fullscreen'] == 1, 'Window did not maximize')
      time.sleep(.15)
      top = client()['at'][1]
      ctl('dispatch', 'hl.dsp.window.fullscreen({ mode = "maximized", action = "unset" })')
      time.sleep(.15)
      return top
    ctl('eval', 'hl.config({ general = { border_size = 0 } })')
    bare = maximized_top()
    frame_config(scratch / 'frame.svg')
    assert maximized_top() == bare + 12, 'The frame did not make room for itself'
    RED, GREEN, BLUE = (255, 0, 0), (0, 255, 0), (0, 0, 255)
    for x, y, color in [(2, 2, RED), (-3, 2, RED), (2, -3, RED), (-3, -3, RED), (15, 5, GREEN), (-16, 5, BLUE), (15, -6, GREEN), (-16, -6, BLUE),
                        (5, 15, GREEN), (5, -16, BLUE), (-6, 15, GREEN), (-6, -16, BLUE)]:
      got = frame_probe(kept, x, y)
      assert got == color, f'frame pixel {x},{y}: expected {color}, got {got}'
    capture('frame')
    # Rounded, its outside corner is open and its inside one is filled.
    outside = frame_probe(kept, 0, 0)
    frame_config(scratch / 'frame.svg', ', decoration = { rounding = 16 }')
    assert frame_probe(kept, 0, 0) != RED and outside == RED, 'The frame did not round with its window'
    assert frame_probe(kept, 15, 15) in (GREEN, RED, BLUE), f'The curve inside the frame is open: {frame_probe(kept, 15, 15)}'
    capture('frame-rounded')
    frame_config(scratch / 'frame.svg', ', decoration = { rounding = 0 }')

    # A change on its own shows without a reload.
    assert frame_probe(kept, 10, 2) == RED
    ctl('eval', 'hl.config({ plugin = { hyprbars = { frame_repeat = 12 } } })')
    time.sleep(.25)
    assert frame_probe(kept, 10, 2) == GREEN, 'A live frame_repeat kept the old frame'
    ctl('eval', 'hl.config({ plugin = { hyprbars = { frame_size = 24, frame_repeat = 24 } } })')
    time.sleep(.25)
    window = by_address(kept)
    assert pixel(window['at'][0] - 22, window['at'][1] - 30 - 22) == RED, 'A live frame_size kept the old frame'
    frame_config(scratch / 'frame.svg')

    # A press on a frame goes to its own window, not to one behind it.
    ctl('dispatch', f'hl.dsp.window.move({{ x = 100, y = 120, window = "address:{kept}" }})')
    behind = spawn_client(['foot', '--app-id=omarchy-titlebars-frames', '--title=Behind', 'sleep', '60'])
    other = wait_for(lambda: [w for w in clients() if w['address'] != kept], 'Frame test client did not map')[0]['address']
    ctl('dispatch', f'hl.dsp.window.move({{ x = 300, y = 200, window = "address:{other}" }})')
    ctl('dispatch', f'hl.dsp.window.alter_zorder({{ mode = "top", window = "address:{kept}" }})')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{other}" }})')
    time.sleep(.25)
    assert frame_probe(kept, 2, 2) == (128, 128, 128), 'The unfocused frame did not change'
    ctl('dispatch', f'hl.dsp.window.alter_zorder({{ mode = "top", window = "address:{kept}" }})')
    window = by_address(kept)
    pointer([f'move {window["at"][0] + window["size"][0] + 10} {window["at"][1] + 200}', 'wait 150', 'down', 'wait 50', 'up', 'wait 100'])
    assert json.loads(ctl('activewindow', '-j'))['address'] == kept, 'A press on the frame went to the window behind it'
    stop_client(behind)
    wait_for(lambda: len(clients()) == 1, 'Frame test client did not unmap')

    # No room is made for an image that can't be drawn, or against the rule.
    # The last is a PNG that says it is 20000 pixels a side.
    (scratch / 'broken.svg').write_text('<svg width="48" height="48"')
    (scratch / 'huge.png').write_bytes(b'\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\x4e\x20\0\0\x4e\x20\x08\x02\0\0\0')
    for bad in (scratch / 'missing.svg', scratch, '/dev/zero', config, scratch / 'broken.svg', scratch / 'huge.png'):
      frame_config(bad)
      assert compositor.poll() is None and maximized_top() == bare, f'{bad} left room for a frame'
    for values in ('frame_slice = 0', 'frame_repeat = 0', 'frame_repeat = 4000', 'frame_size = -4'):
      frame_config(scratch / 'frame.svg')
      ctl('eval', f'hl.config({{ plugin = {{ hyprbars = {{ {values} }} }} }})')
      time.sleep(.25)
      assert compositor.poll() is None and maximized_top() == bare, f'{values} left room for a frame'
    frame_config(scratch / 'frame.svg')
    ctl('eval', 'hl.window_rule({ name = "test-undecorated", match = { class = ".*" }, decorate = false })')
    time.sleep(.25)
    undecorated = maximized_top()
    ctl('eval', 'hl.config({ plugin = { hyprbars = { frame_image = "" } } })')
    time.sleep(.25)
    assert maximized_top() == undecorated, 'An undecorated window left room for a frame'
    ctl('eval', 'hl.window_rule({ name = "test-undecorated", match = { class = ".*" }, decorate = true })')
    frame_config(scratch / 'frame.svg')
    ctl('eval', 'hl.window_rule({ name = "test-no-frame", match = { class = ".*" }, ["hyprbars:no_frame"] = true })')
    time.sleep(.25)
    assert maximized_top() == bare, 'no_frame left room for a frame'
    ctl('reload')
    ctl('dispatch', 'hl.dsp.window.center()')
    time.sleep(.2)
    print('PASS: frames repeat, round, follow focus, take their own presses, and leave no room when they cannot draw', flush=True)

    # Make dispatch deliberately slow, then focus another window after clicking.
    # Both double-click and button actions must keep the decoration owner.
    config.write_text(config.read_text().replace('hyprctl dispatch', 'sleep 0.6; hyprctl dispatch'))
    ctl('reload')
    first_address = client()['address']
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{first_address}" }})')
    ctl('dispatch', f'hl.dsp.window.resize({{ x = 500, y = 350, window = "address:{first_address}" }})')
    ctl('dispatch', f'hl.dsp.window.move({{ x = 60, y = 320, window = "address:{first_address}" }})')
    spawn_client(['foot', '--app-id=omarchy-titlebars-focus-race', '--title=Second window must stay unchanged', 'sleep', '90'])
    windows = wait_for(lambda: clients() if len(clients()) == 2 else None, 'Secondary window did not map')
    second_address = next(window['address'] for window in windows if window['address'] != first_address)
    ctl('dispatch', f'hl.dsp.window.move({{ x = 690, y = 320, window = "address:{second_address}" }})')
    pointer(['move 180 305', 'wait 450', 'down', 'up', 'wait 100', 'down', 'up'])
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
    windows = wait_for(
      lambda: (lambda ws: ws if ws[first_address]['fullscreen'] == 1 else None)({w['address']: w for w in clients()}),
      'Delayed double-click did not maximize clicked window',
      timeout=3.0,
    )
    assert windows[second_address]['fullscreen'] == 0, windows
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{first_address}" }})')
    ctl('dispatch', f'hl.dsp.window.move({{ x = 60, y = 320, window = "address:{first_address}" }})')
    pointer(['move 540 305', 'wait 450', 'down', 'up'])
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
    remaining = wait_for(lambda: clients() if len(clients()) == 1 else None, 'Delayed close did not close clicked window', timeout=3.0)
    assert remaining[0]['address'] == second_address, remaining
    print('PASS: delayed double-click and close target the clicked window after focus changes', flush=True)

    # A bar whose window loses focus before the release, as one minimized from
    # its own button does, must not keep the release armed: the next click in
    # the window would lose its release and the app would see the button held.
    # The client logs its pointer events, so the release it gets is visible.
    pressed = args.artifacts / 'release-client.log'
    with pressed.open('w') as pressed_log:
      released = spawn_client(['foot', '--app-id=omarchy-titlebars-release', '--title=Release must arrive', 'sleep', '90'], env=dict(env, WAYLAND_DEBUG='client'), stderr=pressed_log)
      windows = wait_for(lambda: clients() if len(clients()) == 2 else None, 'Release test window did not map')
      third_address = next(window['address'] for window in windows if window['address'] != second_address)
      ctl('dispatch', f'hl.dsp.window.resize({{ x = 500, y = 350, window = "address:{third_address}" }})')
      ctl('dispatch', f'hl.dsp.window.move({{ x = 60, y = 320, window = "address:{third_address}" }})')
      ctl('dispatch', f'hl.dsp.focus({{ window = "address:{third_address}" }})')
      time.sleep(.25)
      held = spawn_client([str(scratch / 'pointer'), '1280', '800'], stdin=subprocess.PIPE, text=True)
      held.stdin.write('move 180 305\nwait 100\ndown\nwait 600\nup\nwait 100\n')
      held.stdin.close()
      time.sleep(.35)
      ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
      assert held.wait(timeout=10) == 0, 'pointer helper failed'
      stop_client(held)
      pointer(['move 300 500', 'wait 100', 'down', 'wait 80', 'up', 'wait 400'])
    times = [int(t) for t in re.findall(r'wl_pointer#\d+\.button\(\d+, (\d+), 272, \d\)', pressed.read_text(errors='replace'))]
    assert len(times) >= 2 and times[-1] - times[-2] < 300, times
    print('PASS: a titlebar press released after focus moves away leaves the next click intact', flush=True)

    # The focused window's bar can sit under another window, and a press there
    # belongs to the window on top.
    ctl('dispatch', f'hl.dsp.window.move({{ x = 160, y = 220, window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{third_address}" }})')
    ctl('dispatch', f'hl.dsp.window.alter_zorder({{ mode = "top", window = "address:{second_address}" }})')
    time.sleep(.25)
    covered = {window['address']: window for window in clients()}[third_address]
    pointer(['move 300 305', 'wait 100', 'down', 'wait 80', 'move 340 345', 'wait 80', 'up'])
    windows = {window['address']: window for window in clients()}
    assert json.loads(ctl('activewindow', '-j'))['address'] == second_address, windows
    assert windows[third_address]['at'] == covered['at'], windows
    print('PASS: a press over a covered titlebar goes to the window on top', flush=True)
    stop_client(released)
    wait_for(lambda: len(clients()) == 1, 'Release test window did not unmap')

    # A workspace-scoped bar must release its reserved space as soon as a
    # window joins tiling, without waiting for a compositor config reload.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { workspace_tag = "floating-test" } } })')
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "+floating-test", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "disable", window = "address:{second_address}" }})')
    tiled = wait_for(lambda: client() if not client()['floating'] else None, 'Window did not tile')
    assert tiled['at'][1] < 30, tiled
    capture('workspace-tiled-no-titlebar')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "enable", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "set", window = "address:{second_address}" }})')
    wait_for(lambda: client()['fullscreen'] == 1, 'Window did not maximize')
    assert client()['at'][1] >= 30, client()
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "-floating-test", window = "address:{second_address}" }})')
    wait_for(lambda: client()['at'][1] < 30, 'Untagged window kept titlebar space')
    capture('workspace-untagged-no-titlebar')
    print('PASS: workspace-scoped titlebars release space immediately when tiled or untagged', flush=True)

    # Adversarial config values must not abort Hyprland: oversized button
    # borders, invalid add_button sizes (0, negative, float), and negative
    # bar_height with top-edge pointer motion.
    ctl('reload')
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.center({{ window = "address:{second_address}" }})')
    time.sleep(.2)
    ctl('eval', 'hl.config({ plugin = { hyprbars = { button_border_size = 10, button_border_color = "rgb(ffffff)" } } })')
    window = client()
    pointer([f'move {window["at"][0] + 100} {window["at"][1] - 15}', 'wait 100'])
    assert compositor.poll() is None and client()
    ctl('eval', 'hl.config({ plugin = { hyprbars = { button_border_size = 0 } } })')
    for bad_size in ('0', '-10', '18.5'):
      res = subprocess.run(
        ['hyprctl', 'eval', f'hl.plugin.hyprbars.add_button({{ bg_color = "rgb(ff0000)", fg_color = "rgb(ffffff)", size = {bad_size}, icon = "x", action = "true" }})'],
        env=env, capture_output=True, text=True, timeout=5,
      )
      assert res.returncode != 0, f'add_button accepted invalid size {bad_size}: {res.stdout!r}'
      time.sleep(.15)
      assert compositor.poll() is None and client()
    ctl('eval', 'hl.config({ plugin = { hyprbars = { bar_height = -10 } } })')
    time.sleep(.15)
    window = client()
    pointer([f'move {window["at"][0] + 100} {window["at"][1] - 2}', 'wait 80', f'move {window["at"][0] + 120} {window["at"][1] - 4}', 'wait 80'])
    assert compositor.poll() is None and client()
    print('PASS: adversarial button_border_size, add_button size, and negative bar_height do not crash Hyprland', flush=True)
  finally:
    for proc in list(children):
      stop_client(proc)
    compositor.terminate()
    try:
      compositor.wait(timeout=5)
    except subprocess.TimeoutExpired:
      compositor.kill()
      compositor.wait()
    log.close()
