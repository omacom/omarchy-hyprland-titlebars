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
local shift_buttons = io.open("SHIFT_BUTTONS", "r")
if shift_buttons then shift_buttons:close() end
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
  if shift_buttons then
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(ff0000)", fg_color = "rgb(000000)", size = 20, icon = "", action = "true" })
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(0000ff)", fg_color = "rgb(00ff00)", size = 20, icon = "-", shape = "minimize", action = "true" })
  else
    hl.plugin.hyprbars.add_button({ bg_color = "rgb(f7768e)", fg_color = "rgb(1a1b26)", size = 18, icon = "×", action = [[hyprctl dispatch 'hl.dsp.window.close({ window = "address:%WINDOW%" })']] })
  end
end
'''.replace('UNCONFIGURED', str(unconfigured)).replace('FOLLOWS', str(follows)).replace('ICONS', str(icons)).replace('NO_TITLE', str(no_title)).replace('SHIFT_BUTTONS', str(shift_buttons)))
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
    commands = [f'move {start_x} {start_y}', 'wait 100', 'down', 'wait 200']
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
  def png_rgb(path):
    # Minimal PNG decode (bit depth 8, color types 0/2/6) using only stdlib.
    import struct
    import zlib
    data = open(path, 'rb').read()
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    pos = 8
    idat = b''
    w = h = 0
    bitdepth = colortype = 0
    while pos < len(data):
        ln = struct.unpack('>I', data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + ln]
        if typ == b'IHDR':
            w, h, bitdepth, colortype = struct.unpack('>IIBB', chunk[:10])
        elif typ == b'IDAT':
            idat += chunk
        elif typ == b'IEND':
            break
        pos += 12 + ln
    assert bitdepth == 8 and colortype in (0, 2, 6)
    channels = {0: 1, 2: 3, 6: 4}[colortype]
    stride = w * channels
    raw = zlib.decompress(idat)
    out = bytearray(w * h * 3)
    prev = bytearray(stride)
    for y in range(h):
        row = y * (stride + 1)
        f = raw[row]
        line = bytearray(raw[row + 1:row + 1 + stride])
        if f == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 255
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif f == 3:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        for i in range(w):
            base = i * channels
            out[(y * w + i) * 3] = line[base]
            out[(y * w + i) * 3 + 1] = line[base + 1]
            out[(y * w + i) * 3 + 2] = line[base + 2]
        prev = line
    return w, h, out

  def band_bright(name, x0, x1, y0, y1, thr=120):
    w, h, px = png_rgb(str(args.artifacts / f'{name}.png'))
    n = 0
    for y in range(max(0, y0), min(h, y1)):
        for x in range(max(0, x0), min(w, x1)):
            i = (y * w + x) * 3
            if px[i] > thr and px[i + 1] > thr and px[i + 2] > thr:
                n += 1
    return n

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
    commands = [f'move {x} {y}', 'wait 100', 'down', 'wait 200']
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

    # Normalize placement first: the edge drags above can leave the window
    # partially off-screen (e.g. past the left edge), which would put the
    # titlebar outside the pointer's reach.
    ctl('dispatch', f'hl.dsp.window.move({{ x = 340, y = 220, window = "address:{client()["address"]}" }})')
    time.sleep(.3)
    window = client()
    x, y = window['at'][0] + 120, window['at'][1] - 15
    for _ in range(3):
        pointer([f'move {x} {y}', 'wait 450', 'down', 'up', 'wait 100', 'down', 'up'])
        if client()['fullscreen'] == 1:
            break
        time.sleep(.3)
    assert client()['fullscreen'] == 1, client()
    capture('maximized')
    print('PASS: titlebar double-click maximize', flush=True)
    restored = drag_to(650, 220)
    assert restored['fullscreen'] == 0 and restored['size'] == original['size'], restored
    # The grab point must stay under the cursor: a centered restore would put
    # the window's top around half its height above the cursor, not below it
    # where the grab offset places it.
    assert restored['at'][1] > 150, (restored,)
    print('PASS: dragging a maximized titlebar restores its size under the pointer', flush=True)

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

    # A workspace-scoped bar must follow the tag immediately, without waiting
    # for a compositor config reload: a tagged window keeps its bar even when
    # tiled, and untagging releases the reserved space at once.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { tiled_enabled = true, workspace_tag = "floating-test" } } })')
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "+floating-test", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "disable", window = "address:{second_address}" }})')
    time.sleep(.3)
    tiled = client()
    assert not tiled['floating'] and tiled['at'][1] >= 30, tiled
    capture('workspace-tiled-tagged')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "enable", window = "address:{second_address}" }})')
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "set", window = "address:{second_address}" }})')
    wait_for(lambda: client()['fullscreen'] == 1, 'Window did not maximize')
    assert client()['at'][1] >= 30, client()
    before_untag = client()['at'][1]
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "-floating-test", window = "address:{second_address}" }})')
    time.sleep(.3)
    assert before_untag - client()['at'][1] >= 20, client()
    capture('workspace-untagged-no-titlebar')
    print('PASS: workspace_tag follows the tag immediately, tiled included, without a reload', flush=True)

    # Hover mode: a titlebar shows only while the pointer is over the window or
    # its own bar, releasing its reserved space the moment the pointer leaves.
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{second_address}" }})')
    ctl('eval', 'hl.config({ plugin = { hyprbars = { enabled = true, tiled_enabled = true, show_mode = "hover", workspace_tag = "" } } })')
    ctl('dispatch', f'hl.dsp.window.float({{ action = "disable", window = "address:{second_address}" }})')
    time.sleep(.4)
    # Park the pointer off the window: whatever position the previous tests left
    # it at may sit inside it.
    pointer(['move 1276 796', 'wait 150'])
    time.sleep(.4)
    hover_hidden = client()
    assert not hover_hidden['floating'] and hover_hidden['at'][1] < 30, hover_hidden
    capture('hover-hidden')
    pointer(['move 640 400', 'wait 150'])
    time.sleep(.4)
    hover_shown = client()
    assert hover_shown['at'][1] >= 30, (hover_hidden, hover_shown)
    capture('hover-over-window')
    # Hovering the drawn bar itself keeps it up (proximity is the gate only
    # for approaching from outside).
    bar_y = hover_shown['at'][1] - 15
    pointer([f'move 640 {bar_y}', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] >= 30, client()
    capture('hover-over-bar')
    pointer(['move 1276 796', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] < 30, client()
    capture('hover-left')
    print('PASS: hover mode shows the titlebar only while the pointer is over the window or its bar', flush=True)

    # workspace_tag on top of hover: the restriction applies per window type
    # too — an untagged tiled window stays barless under the pointer, tagging
    # it raises its bar while hovered, and removing the tag drops it again.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { workspace_tag = "floating-test" } } })')
    time.sleep(.3)
    pointer(['move 640 400', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] < 30, client()
    capture('hover-untagged-hidden')
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "+floating-test", window = "address:{second_address}" }})')
    time.sleep(.4)
    assert client()['at'][1] >= 30, client()
    capture('hover-tagged-shown')
    ctl('dispatch', f'hl.dsp.window.tag({{ tag = "-floating-test", window = "address:{second_address}" }})')
    time.sleep(.4)
    assert client()['at'][1] < 30, client()
    print('PASS: workspace_tag filters on top of hover per-window-type mode', flush=True)

    # show_mode_cursor_proximity restricts active/hover to positions near the window's
    # top; unset (0) keeps the current default behavior.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { tiled_enabled = true, show_mode = "active", show_mode_cursor_proximity = 50, workspace_tag = "" } } })')
    ctl('dispatch', f'hl.dsp.focus({{ window = "address:{second_address}" }})')
    time.sleep(.3)
    pointer(['move 640 400', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] < 30, client()
    hidden_top = client()['at'][1]
    pointer([f'move 640 {hidden_top + 12}', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] >= 30, client()
    capture('proximity-shown')
    pointer([f'move 640 {hidden_top + 250}', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] < 30, client()
    ctl('eval', 'hl.config({ plugin = { hyprbars = { tiled_enabled = true, show_mode = "active", show_mode_cursor_proximity = 0 } } })')
    time.sleep(.3)
    pointer(['move 640 400', 'wait 150'])
    time.sleep(.4)
    assert client()['at'][1] >= 30, client()
    print('PASS: show_mode_cursor_proximity gates active mode on distance to top; unset restores default', flush=True)
    # A fullscreened window must reclaim the bar's reserved strip when the bar
    # hides, even while other windows share the layout (a monitor recalc alone
    # does not re-position it).
    ctl('eval', 'hl.config({ plugin = { hyprbars = { tiled_enabled = true, show_mode = "hover", show_mode_cursor_proximity = 50, workspace_tag = "" } } })')
    fs_sibling = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-fs-sibling', 'sleep', '90'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      if len(json.loads(ctl('clients', '-j'))) == 2:
        break
      time.sleep(.1)
    assert len(json.loads(ctl('clients', '-j'))) == 2
    fs_addr = [w['address'] for w in json.loads(ctl('clients', '-j')) if w['address'] != second_address][0]
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "set", window = "address:{fs_addr}" }})')
    wait_for(lambda: next(w for w in clients() if w['address'] == fs_addr)['fullscreen'] == 1, 'Window did not maximize')
    pointer(['move 1276 796', 'wait 150'])
    time.sleep(.4)
    hidden_at = next(w for w in clients() if w['address'] == fs_addr)['at'][1]
    pointer([f'move 640 {hidden_at + 12}', 'wait 150'])
    time.sleep(.4)
    shown = next(w for w in clients() if w['address'] == fs_addr)
    assert shown['at'][1] >= hidden_at + 20, (hidden_at, shown)
    capture('fullscreen-proximity-shown')
    pointer([f'move 640 {hidden_at + 250}', 'wait 150'])
    time.sleep(.4)
    after = next(w for w in clients() if w['address'] == fs_addr)
    assert after['at'][1] < shown['at'][1] - 15, (shown, after)
    capture('fullscreen-proximity-hidden')
    ctl('dispatch', f'hl.dsp.window.fullscreen({{ mode = "maximized", action = "unset", window = "address:{fs_addr}" }})')
    stop_client(fs_sibling)
    wait_for(lambda: len(clients()) == 1, 'Fullscreen sibling did not unmap')
    print('PASS: fullscreen bar hide releases reserved space with other windows on the layout', flush=True)
    # Dragging a tiled window by its titlebar must float it and keep the
    # vertical grab point under the cursor, like the maximized-window restore.
    # Two tiled windows are needed so dwindle leaves real draggable tiles; a
    # single window tiles the whole workspace and has nowhere to move.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { tiled_enabled = true, enabled = true, show_mode = "", workspace_tag = "" } } })')
    tile2 = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-tile2', 'sleep', '90'], env=env, stdout=log, stderr=log)
    for _ in range(60):
      if len(json.loads(ctl('clients', '-j'))) == 2:
        break
      time.sleep(.1)
    assert len(json.loads(ctl('clients', '-j'))) == 2
    for a in [second_address] + [w['address'] for w in json.loads(ctl('clients', '-j')) if w['address'] != second_address]:
      ctl('dispatch', f'hl.dsp.window.float({{ action = "disable", window = "address:{a}" }})')
    time.sleep(.4)
    wins = {w['address']: w for w in json.loads(ctl('clients', '-j'))}
    tiled = wins[second_address]
    assert not tiled['floating'] and tiled['at'][1] >= 30, tiled
    # expect the tiled window to be a half-width tile, not full-workspace
    assert tiled['size'][0] < 1000, (tiled, wins)
    gx = tiled['at'][0] + tiled['size'][0] // 2
    gy = tiled['at'][1] - 15
    # Drag right across the sibling tile so the drop lands over it; the
    # native move-drag must float it and re-tile it on release. One pointer
    # process stays alive across the halfway assertion, and the first motion
    # is sent within ~40ms of the press to prove quick flicks still pick up.
    dx, dy = 500, 20
    held = subprocess.Popen([str(scratch / 'pointer'), '1280', '800'], stdin=subprocess.PIPE, text=True, env=env)
    def feed(commands):
      held.stdin.write('\n'.join(commands) + '\n')
      held.stdin.flush()
    # Press, move immediately (within ~40ms of the press, under the 75ms
    # click gate), pause, then keep moving. The drag must still pick up:
    # an early move must not cancel it.
    feed([f'move {gx} {gy}', 'wait 100', 'down', 'wait 20'])
    feed([f'move {round(gx + dx / 24)} {round(gy + dy / 24)}', 'wait 400'])
    for i in range(2, 13):
      feed([f'move {round(gx + dx * i / 24)} {round(gy + dy * i / 24)}', 'wait 40'])
    time.sleep(1.0)
    mid = {w['address']: w for w in json.loads(ctl('clients', '-j'))}[second_address]
    # The centering path puts the window's top roughly half its height above
    # the cursor, far off-screen.
    assert mid['floating'], (tiled, mid)
    for i in range(13, 25):
      feed([f'move {round(gx + dx * i / 24)} {round(gy + dy * i / 24)}', 'wait 25'])
    feed(['wait 100', 'up'])
    held.stdin.close()
    held.wait(timeout=10)
    time.sleep(.15)
    after = {w['address']: w for w in json.loads(ctl('clients', '-j'))}[second_address]
    # The drop returns the window to tiled, restores the tile size, and the
    # native rearrange swaps it into the sibling's slot.
    assert not after['floating'], (tiled, after)
    assert abs(after['size'][0] - tiled['size'][0]) <= 6 and abs(after['size'][1] - tiled['size'][1]) <= 6, (tiled, after)
    assert after['at'][1] >= 30, (tiled, after)
    print('PASS: dragging a tiled titlebar (incl. quick flicks) uses the native drag (float, center, native drop re-tile; clicks never pick up)', flush=True)
    tile2.terminate()
    tile2.wait(timeout=5)
    # Regression: with floating bars disabled, a tiled titlebar drag must keep
    # its bar — Hyprland temporarily floats the window during the drag, and
    # the visibility decision must use the window's starting type, not the
    # transient float.
    ctl('eval', 'hl.config({ plugin = { hyprbars = { floating_enabled = false, tiled_enabled = true, show_mode = "", workspace_tag = "" } } })')
    time.sleep(.3)
    drag2 = subprocess.Popen(['foot', '--app-id=omarchy-titlebars-drag2', 'sleep', '90'], env=env, stdout=log, stderr=log)
    for _ in range(60):
        if len(json.loads(ctl('clients', '-j'))) >= 2:
            break
        time.sleep(.1)
    assert len(json.loads(ctl('clients', '-j'))) >= 2
    for a in [second_address] + [w['address'] for w in json.loads(ctl('clients', '-j')) if w['address'] != second_address]:
        ctl('dispatch', f'hl.dsp.window.float({{ action = "disable", window = "address:{a}" }})')
    time.sleep(.4)
    wins = {w['address']: w for w in json.loads(ctl('clients', '-j'))}
    tiled = wins[second_address]
    assert not tiled['floating'] and tiled['at'][1] >= 30, tiled
    gx = tiled['at'][0] + tiled['size'][0] // 2
    gy = tiled['at'][1] - 15
    held = subprocess.Popen([str(scratch / 'pointer'), '1280', '800'], stdin=subprocess.PIPE, text=True, env=env)
    def feed(cmds):
        held.stdin.write('\n'.join(cmds) + '\n')
        held.stdin.flush()
    feed([f'move {gx} {gy}', 'wait 100', 'down', 'wait 300'])
    feed([f'move {gx + 40} {gy + 20}', 'wait 500'])
    time.sleep(1.0)
    mid = {w['address']: w for w in json.loads(ctl('clients', '-j'))}[second_address]
    assert mid['floating'], (tiled, mid)  # the transient float really happens
    assert mid['at'][1] >= 30, mid  # ...but the bar stays reserved
    capture('tiled-drag-floating-disabled-mid')
    bar_inside = band_bright('tiled-drag-floating-disabled-mid',
                             mid['at'][0], mid['at'][0] + mid['size'][0],
                             mid['at'][1] - 30, mid['at'][1])
    bar_outside = band_bright('tiled-drag-floating-disabled-mid',
                              mid['at'][0] + mid['size'][0] + 60,
                              min(1280, mid['at'][0] + mid['size'][0] + 600),
                              mid['at'][1] - 30, mid['at'][1])
    assert bar_inside > 400 and bar_outside < 20, (mid, bar_inside, bar_outside)  # bar actually drawn mid-drag
    feed(['wait 100', 'up'])
    held.stdin.close()
    held.wait(timeout=10)
    time.sleep(.2)
    after = {w['address']: w for w in json.loads(ctl('clients', '-j'))}[second_address]
    assert not after['floating'] and after['at'][1] >= 30, (tiled, after)
    capture('tiled-drag-floating-disabled')
    print('PASS: tiled titlebar drag keeps its bar while floating bars are disabled', flush=True)
    drag2.terminate()
    drag2.wait(timeout=5)
    ctl('eval', 'hl.config({ plugin = { hyprbars = { tiled_enabled = false, enabled = true, workspace_tag = "" } } })')
    time.sleep(.3)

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
