"""Controlador D-Bus isolado para a sessão virtual do editor na bancada."""
import os
import signal
import socket
import sys
import time

ACTIONS_HELP = """Ações disponíveis (coordenadas em pixels reais 1920x1080):
  ping                  Verifica se o driver responde
  move X Y              Move o ponteiro até (X, Y)
  click X Y             Clique esquerdo em (X, Y)
  dbl X Y               Duplo clique esquerdo em (X, Y)
  rclick X Y            Clique direito em (X, Y)
  cclick X Y            Ctrl + clique esquerdo em (X, Y)
  drag X Y DX DY        Arrasto esquerdo de (X, Y) por (DX, DY)
  rdrag X Y DX DY       Arrasto direito de (X, Y) por (DX, DY)
  puxa X Y DX DY        Inicia arrasto esquerdo sem soltar o botão
  solta                 Solta o botão esquerdo
  dragesc X Y DX DY     Arrasta, pressiona Esc e solta o botão
  rel DX DY             Movimento relativo suave por (DX, DY)
  wheel N               Roda do mouse (N positivo desce, negativo sobe)
  key COMBO             Atalho ou tecla (ex.: esc, enter, ctrl+s)
  keycode CODIGO        Envia keycode evdev (ex.: 87 para F11)
  fullscreen            Alterna tela inteira (evdev KEY_F11)
  hold TECLA SEG        Mantém TECLA pressionada por SEG segundos
  type TEXTO            Digita texto caractere a caractere
  sleep SEG             Aguarda SEG segundos
  shot ARQ              Salva captura PNG em ARQ"""

KEY_F11 = 87
KEYSYMS = dict(
    esc=0xff1b, enter=0xff0d, super=0xffeb, ctrl=0xffe3, shift=0xffe1,
    alt=0xffe9, tab=0xff09, back=0xff08, f1=0xffbe, f2=0xffbf, f3=0xffc0,
    f4=0xffc1, f5=0xffc2, f6=0xffc3, f7=0xffc4, f8=0xffc5, f9=0xffc6,
    f10=0xffc7, f11=0xffc8, f12=0xffc9, delete=0xffff, space=0x20,
    left=0xff51, up=0xff52, right=0xff53, down=0xff54, pgup=0xff55,
    pgdn=0xff56, home=0xff50, end=0xff57,
)


def ks(name: str) -> int:
    if name in KEYSYMS:
        return KEYSYMS[name]
    if len(name) != 1:
        raise ValueError(f'tecla desconhecida: {name}')
    return ord(name)


def run_driver(socket_path: str, bus_path: str):
    if bus_path not in os.environ.get('DBUS_SESSION_BUS_ADDRESS', ''):
        raise RuntimeError('DBUS_SESSION_BUS_ADDRESS não corresponde ao barramento da bancada')
    import gi
    gi.require_version('Gio', '2.0')
    from gi.repository import Gio, GLib

    bus = Gio.bus_get_sync(Gio.BusType.SESSION)

    def call(name, path, iface, method, args=None, sig=None):
        return bus.call_sync(name, path, iface, method, GLib.Variant(sig, args) if sig else None, None, 0, 20000, None)

    try:
        call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
             'RequestName', ('org.freedesktop.impl.portal.desktop.gnome', 4), '(su)')
    except Exception:
        pass

    rd, session_path, last_error = 'org.gnome.Mutter.RemoteDesktop', None, None
    deadline = time.monotonic() + 25.0
    while time.monotonic() < deadline and session_path is None:
        try:
            session_path = call(rd, '/org/gnome/Mutter/RemoteDesktop', rd, 'CreateSession').unpack()[0]
            call(rd, session_path, rd + '.Session', 'Start')
        except Exception as error:
            last_error, session_path = error, None
            time.sleep(0.5)
    if session_path is None:
        raise RuntimeError(f'falha ao iniciar RemoteDesktop: {last_error}')

    def send(method, args=None, sig=None):
        return call(rd, session_path, rd + '.Session', method, args, sig)

    def move(x: float, y: float):
        send('NotifyPointerMotionRelative', (-5000.0, -5000.0), '(dd)')
        time.sleep(0.03)
        send('NotifyPointerMotionRelative', (float(x), float(y)), '(dd)')
        time.sleep(0.06)

    def button(code: int, pressed: bool):
        send('NotifyPointerButton', (code, pressed), '(ib)')
        time.sleep(0.07)

    def click_at(x: float, y: float, code: int = 272, count: int = 1):
        move(x, y)
        for _ in range(count):
            button(code, True)
            button(code, False)

    def key_event(sym: int, pressed: bool):
        send('NotifyKeyboardKeysym', (sym, pressed), '(ub)')
        time.sleep(0.05)

    def keycode_tap(code: int):
        send('NotifyKeyboardKeycode', (code, True), '(ub)')
        time.sleep(0.05)
        send('NotifyKeyboardKeycode', (code, False), '(ub)')
        time.sleep(0.05)

    def drag_steps(dx: float, dy: float, steps: int = 12, pause: float = 0.05):
        for _ in range(steps):
            send('NotifyPointerMotionRelative', (dx / steps, dy / steps), '(dd)')
            time.sleep(pause)

    def execute(line: str) -> str:
        cmd, *args = line.split(' ')
        if cmd == 'ping':
            return 'ok'
        if cmd == 'move':
            move(float(args[0]), float(args[1]))
        elif cmd in ('click', 'rclick', 'dbl'):
            click_at(float(args[0]), float(args[1]), 273 if cmd == 'rclick' else 272, 2 if cmd == 'dbl' else 1)
        elif cmd == 'cclick':
            key_event(ks('ctrl'), True)
            click_at(float(args[0]), float(args[1]))
            key_event(ks('ctrl'), False)
        elif cmd in ('drag', 'rdrag', 'puxa', 'dragesc'):
            code = 273 if cmd == 'rdrag' else 272
            x, y, dx, dy = map(float, args)
            move(x, y)
            button(code, True)
            drag_steps(dx, dy)
            if cmd == 'dragesc':
                key_event(ks('esc'), True)
                key_event(ks('esc'), False)
                time.sleep(0.2)
            if cmd != 'puxa':
                button(code, False)
        elif cmd == 'solta':
            button(272, False)
        elif cmd == 'rel':
            drag_steps(float(args[0]), float(args[1]), steps=20, pause=0.016)
        elif cmd == 'wheel':
            direction = 1 if int(args[0]) > 0 else -1
            for _ in range(abs(int(args[0]))):
                send('NotifyPointerAxisDiscrete', (0, direction), '(ui)')
                time.sleep(0.04)
        elif cmd == 'key':
            combo = [ks(part) for part in args[0].split('+')] if args[0] != '+' else [ord('+')]
            for sym in combo: key_event(sym, True)
            for sym in reversed(combo): key_event(sym, False)
        elif cmd == 'keycode':
            keycode_tap(int(args[0]))
        elif cmd == 'fullscreen':
            keycode_tap(KEY_F11)
        elif cmd == 'hold':
            key_event(ks(args[0]), True)
            time.sleep(float(args[1]))
            key_event(ks(args[0]), False)
        elif cmd == 'type':
            for ch in ' '.join(args):
                key_event(ord(ch), True)
                key_event(ord(ch), False)
        elif cmd == 'sleep':
            time.sleep(float(args[0]))
        elif cmd == 'shot':
            ok = call('org.gnome.Shell.Screenshot', '/org/gnome/Shell/Screenshot',
                      'org.gnome.Shell.Screenshot', 'Screenshot', (False, False, ' '.join(args)), '(bbs)').unpack()
            if not ok or not ok[0]:
                raise RuntimeError('captura falhou')
        else:
            raise ValueError(f'ação desconhecida: {cmd}')
        return 'ok'

    running = True
    def _stop(_signum, _frame):
        nonlocal running
        running = False
    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)

    if os.path.exists(socket_path): os.unlink(socket_path)
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        server.bind(socket_path); server.listen(1); server.settimeout(0.5)
        print('pronto', flush=True)
        while running:
            try: conn, _ = server.accept()
            except socket.timeout: continue
            with conn, conn.makefile('rw', encoding='utf-8') as stream:
                for raw_line in stream:
                    if not (line := raw_line.rstrip('\n')): continue
                    try: answer = execute(line)
                    except Exception as error: answer = f'ERRO {error}'
                    stream.write(f'{line} -> {answer}\n'); stream.flush()
    finally:
        server.close()
        if os.path.exists(socket_path): os.unlink(socket_path)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.stderr.write('Uso: bench_driver.py <socket_path> <bus_path>\n')
        sys.exit(2)
    run_driver(sys.argv[1], sys.argv[2])
