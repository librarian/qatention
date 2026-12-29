"""Loopback HTTPS + ATEN TLS fixture for the hardware checker and QEMU guest."""
import http.server
import json
import os
from pathlib import Path
import socketserver
import ssl
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from capture_shutdown_test import Server, mock_ocr, read_exact, running

CERTS = Path(__file__).with_name('certificates')
LOGIN = {'username': 'fixture', 'password': 'private-fixture-password'}


class Console(socketserver.BaseRequestHandler):
    def handle(self):
        sock = self.request
        sock.settimeout(8)

        def expect(message):
            if read_exact(sock, len(message)) != message:
                raise ValueError('unexpected client message')

        try:
            banner = b'RFB 003.008\n'
            sock.sendall(banner)
            expect(banner)
            sock.sendall(b'\x01\x10' + bytes(24))
            expect(b'\x10' + struct.pack('24s24s', b'token', b'pass'))
            w, h = self.server.size
            sock.sendall(bytes(4) + struct.pack('>HH', w, h) + bytes(32))
            expect(bytes.fromhex('00 37070780360001'))
            for pixels in self.server.frames:
                # Ignore incremental requests while waiting for an explicit refresh.
                while True:
                    request = read_exact(sock, 10)
                    if request not in (struct.pack('>BB4xHH', 3, n, w, h) for n in (0, 1)):
                        raise ValueError('expected framebuffer request')
                    if not request[1]:
                        break
                # QEMU captures its second frame only after the client requests it.
                data = b'\x01' + bytes(9) + (pixels() if callable(pixels) else pixels)
                sock.sendall(struct.pack('>2xH4xHH8xI', 1, w, h, len(data)) + data)
            self.server.sent = True
            if hasattr(self.server, 'forward_input'):
                self.server.forward_input(sock)
                return
            while sock.recv(4096):
                pass
        except (OSError, EOFError, ValueError) as error:
            if not self.server.sent:
                self.server.error = str(error) or 'incomplete console session'


class Web(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.rfile.read(int(self.headers['Content-Length']))
        self.send_response(200)
        self.send_header('Set-Cookie', 'SID=fixture; Path=/')
        self.end_headers()

    def do_GET(self):
        if self.path == '/cgi/logout.cgi':
            self.server.logouts += 1
            self.send_response(self.server.logout_status)
            self.end_headers()
            return
        args = ['127.0.0.1', 'token', 'pass', 'host', '5900', '623', '1', '1',
                '1', str(self.server.console_port)]
        xml = ''.join(f'<argument>{value}</argument>' for value in args)
        self.send_response(200)
        self.end_headers()
        self.wfile.write(f'<jnlp><application-desc>{xml}</application-desc></jnlp>'.encode())


def exercise(executable, size, frames, *options, logout_status=200):
    with tempfile.TemporaryDirectory() as work:
        chain = Path(work) / 'chain.pem'
        chain.write_bytes((CERTS / 'leaf.pem').read_bytes() + (CERTS / 'issuer.pem').read_bytes())
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(chain, CERTS / 'leaf.key')
        with Server(('127.0.0.1', 0), Console) as console, \
                http.server.ThreadingHTTPServer(('127.0.0.1', 0), Web) as web:
            console.size, console.frames = size, frames
            console.sent, console.error = False, None
            web.console_port = console.server_address[1]
            web.logouts, web.logout_status = 0, logout_status
            for server in (console, web):
                server.socket = tls.wrap_socket(server.socket, server_side=True)
            with running(console), running(web):
                result = subprocess.run(
                    [executable, '--host', '127.0.0.1', '--web-port', str(web.server_port),
                     '--ca-file', str(CERTS / 'root.pem'), '--timeout', '3', *options],
                    input=json.dumps(LOGIN) + '\n', text=True, capture_output=True, timeout=16)
            if LOGIN['password'] in result.stdout + result.stderr:
                raise AssertionError('credential appeared in output')
            if result.returncode not in (0, 1) or web.logouts != 1 or not console.sent:
                raise AssertionError((result.returncode, result.stdout, result.stderr, console.error, web.logouts))
            report = json.loads(result.stdout)
            if report['passed'] != (result.returncode == 0):
                raise AssertionError(report)
            return report


class HardwareTests(unittest.TestCase):
    def test_video(self):
        report = exercise(sys.argv[1], (8, 8), [bytes(128), b'\xff' * 128],
                          '--expect-protocol', 'aten', '--expect-size', '8x8')
        self.assertTrue(report['passed'], report)
        self.assertNotIn('screenText', report)
        self.assertEqual(report['packets'], 2)
        self.assertEqual(report['mismatches'], 0)

    @unittest.skipIf(os.name == 'nt', 'mock OCR uses a shebang')
    def test_screen_text(self):
        with mock_ocr():
            report = exercise(sys.argv[1], (8, 8), [bytes(128)] * 2, '--ocr')
        self.assertTrue(report['passed'], report)
        expected = '' if Path(sys.argv[1]).with_name('tesseract').exists() else 'Boot menu\nPress Enter'
        self.assertEqual(report['screenText'], expected)

    @unittest.skipIf(Path(sys.argv[1]).with_name('tesseract').exists(), 'bundled engine present')
    def test_missing_ocr(self):
        with tempfile.TemporaryDirectory() as empty, patch.dict(os.environ, PATH=empty):
            report = exercise(sys.argv[1], (8, 8), [bytes(128)] * 2, '--ocr')
        self.assertEqual(report['failures'], ['ocr'])
        self.assertIn('Tesseract', report['ocrError'])
        self.assertNotIn('screenText', report)

    def test_wrong_expectations_and_rejected_logout(self):
        report = exercise(sys.argv[1], (8, 8), [bytes(128)] * 2, '--expect-protocol', 'megarac',
                          '--expect-size', '800x600', logout_status=403)
        self.assertCountEqual(report['failures'], ['protocol', 'resolution', 'logout'])
        self.assertEqual(report['logoutHttp'], 403)

    def test_stalled_video(self):
        report = exercise(sys.argv[1], (8, 8), [bytes(128)])
        self.assertEqual(report['failures'], ['refresh'])

    def test_invalid_input(self):
        result = subprocess.run([sys.argv[1], '--host', '127.0.0.1'], input='{}\n',
                                text=True, capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 2)


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
