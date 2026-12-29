"""CLI must finish web logout after capture and after virtual-media detachment."""
import base64
import contextlib
import json
import http.server
import os
from pathlib import Path
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

EXECUTABLE = str(Path(sys.argv[1]).resolve())


def read_exact(connection, length):
    data = b''
    while len(data) < length:
        part = connection.recv(length - len(data))
        if not part:
            raise EOFError
        data += part
    return data


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


class ConsolePeer(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(5)
        try:
            self.request.sendall(b'RFB 003.008\n')
            read_exact(self.request, 12)
            self.request.sendall(b'\x01\x10' + bytes(24))  # ATEN security challenge.
            read_exact(self.request, 49)
            initialization = bytearray(36)
            size = 8 if self.server.aspeed else 2
            struct.pack_into('>HH', initialization, 0, size, size)
            self.request.sendall(bytes(4) + initialization)
            expected = bytes.fromhex('00 37070780360001 030000000000') + struct.pack('>HH', size, size)
            self.server.startup = read_exact(self.request, len(expected))
            if self.server.startup != expected:
                self.server.error = self.server.startup.hex()
                return
            rectangle = bytearray(24)
            struct.pack_into('>H', rectangle, 2, 1)
            struct.pack_into('>HHI', rectangle, 8, size, size, 0x57 if self.server.aspeed else 0)
            payload = bytes.fromhex('000001bc0000205300000000') if self.server.aspeed else b'\x01' + bytes(17)
            struct.pack_into('>I', rectangle, 20, len(payload))
            if self.server.agent == 'controls':
                # A powered-off host has no usable framebuffer.
                struct.pack_into('>HH', rectangle, 8, 0x8000, 0x8000)
                struct.pack_into('>I', rectangle, 20, 0)
                self.request.sendall(bytes.fromhex('37000000') + rectangle)
                while True:
                    kind = read_exact(self.request, 1)[0]
                    if kind == 0x1a:
                        self.server.power.append(read_exact(self.request, 1)[0])
                        self.request.sendall(bytes.fromhex('37000001'))
                    elif kind == 0x32:
                        self.server.display.append(read_exact(self.request, 4))
                    elif kind in (3, 0x15, 0x37):
                        read_exact(self.request, {3: 9, 0x15: 8, 0x37: 0}[kind])
                    else:
                        self.server.error = f'unexpected control packet {kind}'
                        return
            self.request.sendall(rectangle + payload)
            if self.server.agent:
                # The agent explicitly requests one more non-incremental frame.
                while True:
                    message = read_exact(self.request, 10)
                    if message == expected[-10:]:
                        self.request.sendall(rectangle + payload)
                        break
                while True:
                    kind = read_exact(self.request, 1)[0]
                    if kind == 4:
                        self.server.keys.append(bytes([kind]) + read_exact(self.request, 17))
                    elif kind == 5:
                        self.server.pointers.append(bytes([kind]) + read_exact(self.request, 17))
                    elif kind in (3, 0x15, 0x37):
                        read_exact(self.request, {3: 9, 0x15: 8, 0x37: 0}[kind])
                    else:
                        self.server.error = f'unexpected agent packet {kind}'
                        return
            while self.request.recv(4096):
                pass
        except (EOFError, OSError):
            pass


class MediaPeer(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(5)
        try:
            while True:
                header = read_exact(self.request, 8)
                if header[1] == 0x80:  # Vendor's fixed 246-byte attachment record.
                    read_exact(self.request, 238)
                    self.request.sendall(struct.pack('>I', 2) + struct.pack('<I', 1) + b'\0')
                    continue
                command = struct.unpack_from('>I', header)[0]
                read_exact(self.request, struct.unpack_from('<I', header, 4)[0])
                payload = b''
                if command == 8:
                    response, payload = 9, bytes.fromhex('03ffffff')
                elif command == 10:
                    response = 11
                elif command == 5:
                    self.server.detached = True
                    self.server.detach_count += 1
                    response = 6
                else:
                    continue  # Device configuration, no reply required.
                self.request.sendall(struct.pack('>I', response) + struct.pack('<I', len(payload)) + payload)
        except (EOFError, OSError):
            pass


@contextlib.contextmanager
def running(server):
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


@contextlib.contextmanager
def mock_ocr():
    with tempfile.TemporaryDirectory() as work:
        engine = Path(work) / 'tesseract'
        engine.write_text(f"""#!{sys.executable}
import sys
assert sys.argv[1:3] == ['stdin', 'stdout']
assert sys.stdin.buffer.read().startswith(b'P5')
print('Boot menu')
print('Press Enter')
""")
        engine.chmod(0o700)
        with patch.dict(os.environ, PATH=work):
            yield


class ShutdownTests(unittest.TestCase):
    def exercise(self, mount, raw=False, aspeed=False, ocr=False, agent=False):
        routes = []
        logout_after_detach = []
        with running(Server(('127.0.0.1', 0), ConsolePeer)) as console, \
                running(Server(('127.0.0.1', 0), MediaPeer)) as media:
            media.detached = False
            media.detach_count = 0
            console.power = []
            console.display = []
            console.aspeed = aspeed
            console.agent = agent
            console.keys = []
            console.pointers = []
            console.error = None

            class WebPeer(http.server.BaseHTTPRequestHandler):
                def log_message(self, *_args):
                    pass

                def do_POST(self):
                    self.rfile.read(int(self.headers.get('Content-Length', 0)))
                    self.respond(True)

                def do_GET(self):
                    self.respond(False)

                def respond(self, login):
                    routes.append(self.path)
                    if self.path == '/cgi/logout.cgi':
                        logout_after_detach.append(media.detached)
                    arguments = ['127.0.0.1', 'token', 'pass', 'host',
                                 str(console.server_address[1]), str(media.server_address[1]),
                                 '1', '1', '0', '5900']
                    launch = '<jnlp><application-desc>' + ''.join(
                        '<argument>' + value + '</argument>' for value in arguments
                    ) + '</application-desc></jnlp>'
                    body = b'OK' if login else launch.encode()
                    self.send_response(200)
                    if login:
                        self.send_header('Set-Cookie', 'SID=fixture; Path=/')
                    self.send_header('Content-Length', str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)

            with running(http.server.ThreadingHTTPServer(('127.0.0.1', 0), WebPeer)) as web, \
                    tempfile.TemporaryDirectory() as work:
                args = [EXECUTABLE, '--http', '--host', '127.0.0.1', '--user', 'fixture',
                        '--web-port', str(web.server_port)]
                if agent:
                    if agent == 'controls':
                        self.check_controls(args, work)
                        self.assertEqual(console.power, [1, 2, 3, 0])
                        self.assertEqual(console.display, [bytes.fromhex('000901bc')])
                        self.assertEqual(media.detach_count, 2)
                        self.assertEqual(logout_after_detach, [True])
                        self.assertIsNone(console.error)
                    else:
                        self.check_agent(args, work, agent == 'quit')
                    if agent == 'quit':
                        expected = []
                        # F11, Ctrl+Alt+Del, then A! and Enter. Reject the
                        # unsupported text in full, including its ASCII prefix.
                        for chord in [(0x44,), (0xe0, 0xe2, 0x4c), (0xe1, 4), (0xe1, 0x1e), (0x28,),
                                      (0xe1, 0x14), (0x1d,), (0xe6, 0x14)]:
                            for down, keys in [(1, chord), (0, reversed(chord))]:
                                expected.extend(struct.pack('>BxB2xI9x', 4, down, k) for k in keys)
                        self.assertEqual(console.keys, expected)
                        # Move, right double click, middle drag and two down wheel ticks.
                        # Invalid requests must send nothing, even a preliminary move.
                        pointers = [(0, 1, 0), (0, 0, 1), (4, 0, 1), (0, 0, 1),
                                    (4, 0, 1), (0, 0, 1), (0, 0, 0), (2, 0, 0),
                                    (2, 1, 1), (0, 1, 1), (0, 1, 0), (16, 1, 0),
                                    (0, 1, 0), (16, 1, 0), (0, 1, 0)]
                        self.assertEqual(console.pointers,
                                         [struct.pack('>BxBHH11x', 5, *step) for step in pointers])
                        self.assertIsNone(console.error)
                    self.assertEqual(routes.count('/cgi/login.cgi'), 1)
                    self.assertEqual(routes.count('/cgi/logout.cgi'), 1)
                    self.assertFalse(list(Path(work).iterdir()))
                    return
                args += ['--ocr'] if ocr else ['--output', str(Path(work) / 'screen.bmp')]
                packet = Path(work) / 'capture.raw'
                if raw:
                    args += ['--raw-output', str(packet)]
                if mount:
                    image = Path(work) / 'fixture.iso'
                    image.write_bytes(bytes(2048))
                    args += ['--mount-iso', str(image), '--timeout', '1']
                result = subprocess.run(args, input='fixture\n', text=True, capture_output=True,
                                        timeout=10, env=os.environ.copy(), cwd=work)
                if ocr:
                    expected = '\n' if Path(EXECUTABLE).with_name('tesseract').exists() else 'Boot menu\nPress Enter\n'
                    self.assertEqual(result.stdout, expected, result.stderr)
                    self.assertFalse(list(Path(work).glob('*.bmp')))
                self.assertIsNone(console.error)
                self.assertEqual(result.returncode, int(raw and not aspeed), result.stderr)
                if raw:
                    self.assertTrue((Path(work) / 'screen.bmp').read_bytes().startswith(b'BM'))
                    if aspeed:
                        self.assertEqual(packet.read_bytes(), bytes.fromhex('000001bc0000205300000000'))
                    else:
                        self.assertIn('No ATEN ASPEED packet', result.stderr)
                        self.assertFalse(packet.exists())
                self.assertIn('/cgi/logout.cgi', routes)
                if mount:
                    self.assertTrue(media.detached)
                    self.assertEqual(logout_after_detach, [True])

    def test_agent_controls(self):
        self.exercise(False, agent='controls')

    def check_controls(self, args, work):
        image = Path(work) / 'test disc.iso'
        image.write_bytes(bytes(2048))
        (Path(work) / 'empty.iso').touch()
        commands = [
            dict(op='status'), dict(op='screenshot'),
            dict(op='power', action='bogus'), dict(op='power', action='on'),
            dict(op='display', quality=12, mode=444, fps=30),
            dict(op='display', quality=9, fps=30, fullSeconds=2),
            dict(op='mount-iso', path='empty.iso'),
            dict(op='mount-iso', path=image.name), dict(op='status'),
            dict(op='mount-iso', path=image.name), dict(op='power', action='reset'),
            dict(op='unmount-iso'), dict(op='status'),
            dict(op='mount-iso', path=image.name),
            dict(op='power', action='soft-off'), dict(op='power', action='off'),
            dict(op='quit')]
        data = 'fixture\n' + ''.join(json.dumps(dict(c, id=i)) + '\n'
                                     for i, c in enumerate(commands))
        result = subprocess.run([*args, '--agent', '--timeout', '2'], input=data,
                                capture_output=True, text=True, cwd=work, timeout=10)
        image.unlink()
        (Path(work) / 'empty.iso').unlink()
        self.assertEqual(result.returncode, 0, result.stderr)
        ready, *answers = map(json.loads, result.stdout.splitlines())
        self.assertEqual(ready['frame'], 0)
        self.assertEqual([a['id'] for a in answers], list(range(len(commands))))
        self.assertEqual([a['id'] for a in answers if not a['ok']], [1, 2, 4, 6, 9], answers)
        self.assertEqual(answers[0]['powerState'], 'off')
        self.assertEqual(answers[3]['result'], 'sent')
        self.assertEqual(answers[8]['powerState'], 'on')
        self.assertTrue(answers[8]['mounted'])
        self.assertFalse(answers[12]['mounted'])
        self.assertEqual([answers[8][k] for k in ('quality', 'mode', 'fps', 'fullSeconds')],
                         [9, 444, 30, 2])

    def check_agent(self, args, work, quit_request):
        with subprocess.Popen([*args, '--agent', '--timeout', '1'], cwd=work,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as process:
            try:
                # The password and first request may arrive in the same write.
                process.stdin.write('fixture\n{"id":1,"op":"status"}\n')
                process.stdin.flush()
                ready = json.loads(process.stdout.readline())
                self.assertEqual(ready['event'], 'ready')
                status = json.loads(process.stdout.readline())
                self.assertEqual((status['id'], status['frame']), (1, 1))
                if not quit_request:
                    process.communicate(timeout=5)
                    self.assertEqual(process.returncode, 0)
                    return
                time.sleep(1.1)  # --timeout must not end an established session.
                self.assertTrue(status['canSendInput'])
                self.assertIn('ru', status['layouts'])
                self.assertIn('rus', status['languages'])
                commands = [{'op': op} for op in ('ocr', 'refresh', 'screenshot', 'invalid', 'ocr')]
                commands += [{'op': 'key', 'key': 'F11'},
                             {'op': 'key', 'key': 'Ctrl+Alt+Delete'},
                             {'op': 'key', 'key': 'bogus'},
                             {'op': 'type', 'text': 'abcλ'},
                             {'op': 'type', 'text': 'A!\r\n'},
                             {'op': 'type', 'layout': 'ru', 'text': 'Й'},
                             {'op': 'type', 'layout': 'de', 'text': 'y@'},
                             {'op': 'type', 'layout': 'unknown', 'text': 'a'},
                             {'op': 'ocr', 'language': 'eng+rus'},
                             {'op': 'ocr', 'language': 'unknown'},
                             {'op': 'mouse', 'action': 'move', 'x': 1, 'y': 0},
                             {'op': 'mouse', 'action': 'click', 'button': 'right',
                              'x': 0, 'y': 1, 'count': 2},
                             {'op': 'mouse', 'action': 'drag', 'button': 'middle',
                              'x': 0, 'y': 0, 'toX': 1, 'toY': 1},
                             {'op': 'mouse', 'action': 'scroll', 'x': 1, 'y': 0, 'steps': -2},
                             {'op': 'mouse', 'action': 'click', 'x': 2, 'y': 0},
                             {'op': 'mouse', 'action': 'drag', 'x': 0, 'y': 1, 'toX': 1},
                             {'op': 'mouse', 'action': 'click', 'x': 1, 'y': 0, 'button': 'bad'},
                             {'op': 'quit'}]
                data = ''.join(json.dumps(dict(command, id=n)) + '\n'
                               for n, command in enumerate(commands))
                stdout, stderr = process.communicate(data, timeout=8)
                self.assertEqual(process.returncode, 0, stderr)
                replies = [json.loads(line) for line in stdout.splitlines()]
                self.assertEqual([r['id'] for r in replies], list(range(len(commands))))
                self.assertEqual([r['id'] for r in replies if not r['ok']], [3, 7, 8, 12, 14, 19, 20, 21], replies)
                self.assertEqual(replies[9]['typed'], 3)
                self.assertIn('screenText', replies[0])
                self.assertEqual(replies[1]['frame'], 2)
                self.assertTrue(base64.b64decode(replies[2]['pngBase64']).startswith(b'\x89PNG'))
                self.assertEqual(replies[4]['frame'], 2)
            finally:
                if process.poll() is None:
                    process.kill()

    @unittest.skipIf(os.name == 'nt', 'mock OCR uses a shebang')
    def test_agent(self):
        with mock_ocr():
            self.exercise(False, agent='quit')

    def test_agent_eof(self):
        self.exercise(False, agent='eof')

    @unittest.skipIf(os.name == 'nt', 'mock OCR uses a shebang')
    def test_ocr_only(self):
        with mock_ocr():
            self.exercise(False, ocr=True)

    def test_capture_logs_out(self):
        self.exercise(False)

    def test_raw_requires_distinct_live_output(self):
        for options, message in [
                (['--mount-iso', 'disk.iso'], 'requires a live screenshot'),
                (['--replay-video', 'trace'], 'requires a live screenshot'),
                (['--host', 'localhost', '--output', 'same'], 'paths must differ')]:
            with self.subTest(options=options):
                result = subprocess.run([EXECUTABLE, '--raw-output', 'same', *options],
                                        input='', text=True, capture_output=True, timeout=5)
                self.assertEqual(result.returncode, 1)
                self.assertIn(message, result.stderr)

    def test_raw_aspeed_packet(self):
        self.exercise(False, raw=True, aspeed=True)

    def test_raw_missing_for_hermon(self):
        self.exercise(False, raw=True)

    def test_unmount_precedes_logout(self):
        self.exercise(True)


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0]])
