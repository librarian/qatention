"""Boot QEMU's IPMI simulator and feed actual guest VGA pixels to the ATEN fixture."""
import contextlib
import hashlib
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

from capture_shutdown_test import Server, read_exact, running
from hardware_fixture import Console, exercise


def command(stream, name, **args):
    stream.write(json.dumps({'execute': name, 'arguments': args}).encode() + b'\n')
    while True:
        reply = json.loads(stream.readline())
        if 'error' in reply:
            raise RuntimeError(reply['error'])
        if 'return' in reply:
            return reply['return']


def screen(stream, path, channel=None):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        command(stream, 'screendump', filename=str(path))
        magic, dims, maxval, pixels = path.read_bytes().split(b'\n', 3)
        w, h = map(int, dims.split())
        if magic != b'P6' or maxval != b'255' or len(pixels) != w*h*3:
            raise ValueError('invalid QEMU PPM')
        color = pixels[:3]
        if channel is None:
            # BIOS text mode follows the two solid VGA screens. Wait for
            # stable pixels so a partial line cannot pass as a complete frame.
            if (w, h) == (720, 400) and any(pixels):
                time.sleep(0.1)
                command(stream, 'screendump', filename=str(path))
                if path.read_bytes().endswith(pixels):
                    rgb555 = bytearray()
                    for r, g, b in zip(pixels[::3], pixels[1::3], pixels[2::3]):
                        rgb555.extend(struct.pack('<H', (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3)))
                    return (w, h), rgb555
        elif color[channel] >= 248 and sum(color) == color[channel] and pixels == color * (w*h):
            # A solid guest screen. Convert its actual palette value to RGB555.
            r, g, b = color
            word = (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3)
            return (w, h), struct.pack('<H', word) * (w*h)
        time.sleep(0.05)
    raise RuntimeError(f'guest did not reach channel {channel}, last screen {dims}, first pixel {color!r}')


@contextlib.contextmanager
def guest(qemu, nasm, work):
    image = work / 'boot.img'
    subprocess.run([nasm, '-f', 'bin', '-o', image, Path(__file__).with_name('qemu_guest.asm')],
                   check=True, timeout=5)
    with socket.socket(socket.AF_UNIX) as control:
        control.bind(str(work / 'qmp'))
        control.listen(1)
        control.settimeout(5)
        with subprocess.Popen([
            qemu, '-machine', 'pc,accel=tcg', '-m', '32', '-display', 'none',
            '-debugcon', 'file:input.log',
            '-nic', 'none', '-no-reboot', '-serial', 'none', '-monitor', 'none',
            '-drive', 'file=boot.img,format=raw,if=ide,snapshot=on',
            '-device', 'ipmi-bmc-sim,id=bmc',
            '-device', 'isa-ipmi-kcs,bmc=bmc,ioport=0xca2',
            '-qmp', 'unix:qmp,server=off'], cwd=work) as vm:
            try:
                sock, _ = control.accept()
                with sock, sock.makefile('rwb', buffering=0) as stream:
                    sock.settimeout(4)
                    if 'QMP' not in json.loads(stream.readline()):
                        raise RuntimeError('missing QMP greeting')
                    command(stream, 'qmp_capabilities')
                    size, green = screen(stream, work / 'screen.ppm', 1)
                    def refreshed():
                        command(stream, 'send-key', keys=[{'type': 'qcode', 'data': 'spc'}])
                        second_size, blue = screen(stream, work / 'screen.ppm', 2)
                        if size != second_size:
                            raise AssertionError('guest changed resolution')
                        return blue

                    def text_screen():
                        command(stream, 'send-key', keys=[{'type': 'qcode', 'data': 'spc'}])
                        return screen(stream, work / 'screen.ppm')

                    yield size, [green, refreshed], text_screen, stream
            finally:
                vm.kill()


def forward_input(sock, stream):
    # Translate the agent's ATEN packets to QEMU PS/2 events. Ignore video
    # requests and keepalives while the guest remains on its text screen.
    x = y = buttons = 0
    while True:
        kind = read_exact(sock, 1)[0]
        if kind in (3, 0x15, 0x37):
            read_exact(sock, {3: 9, 0x15: 8, 0x37: 0}[kind])
            continue
        data = read_exact(sock, 17)
        if kind == 4:
            usage = struct.unpack_from('>I', data, 4)[0]
            key = {0x12: 'o', 0x0e: 'k', 0x28: 'ret'}[usage]
            events = [{'type': 'key', 'data': {'down': bool(data[1]),
                       'key': {'type': 'qcode', 'data': key}}}]
        elif kind == 5:
            mask, px, py = struct.unpack_from('>BHH', data, 1)
            events = [{'type': 'rel', 'data': {'axis': axis, 'value': delta}}
                      for axis, delta in [('x', px-x), ('y', py-y)] if delta]
            if buttons != mask:
                events.append({'type': 'btn', 'data': {'button': 'left', 'down': bool(mask & 1)}})
            x, y, buttons = px, py, mask
        else:
            raise AssertionError(f'Unexpected input packet {kind}')
        if events:
            command(stream, 'input-send-event', events=events)


def agent_input(capture, work, stream, size, pixels):
    def wait_guest(marker):
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if (work / 'input.log').read_bytes() == marker:
                return
            time.sleep(0.02)
        raise AssertionError(f'Guest did not confirm {marker!r}')

    with Server(('127.0.0.1', 0), Console) as console, running(console):
        console.size, console.frames, console.sent = size, [pixels], False
        console.forward_input = lambda sock: forward_input(sock, stream)
        args = ['127.0.0.1', 'token', 'pass', 'host', console.server_address[1], 623, 1, 1, 0, 5900]
        launch = work / 'console.jnlp'
        launch.write_text('<jnlp>' + ''.join(f'<argument>{v}</argument>' for v in args) + '</jnlp>')
        with subprocess.Popen([*capture, '--agent', '--host', '127.0.0.1', '--jnlp', launch],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as agent:
            def exchange(**request):
                if request:
                    agent.stdin.write(json.dumps(request) + '\n')
                    agent.stdin.flush()
                reply = json.loads(agent.stdout.readline())
                if not reply['ok']:
                    raise AssertionError(reply)
                return reply

            try:
                exchange()
                result = exchange(op='ocr', words=True)
                words = result['words']
                if [(w['text'], w['line']) for w in words] != [
                        ('System', 1), ('ready', 1), ('Console', 2), ('login:', 2)]:
                    raise AssertionError(result)
                exchange(op='type', text='ok')
                exchange(op='key', key='Enter')
                wait_guest(b'K')
                target = words[0]
                x = target['x'] + target['width']//2
                y = target['y'] + target['height']//2
                if not (18 <= x < 72 and 16 <= y < 32):
                    raise AssertionError(f'Word outside expected VGA text cells: {target}')
                exchange(op='mouse', action='click', x=x, y=y)
                wait_guest(b'KM')
                exchange(op='quit')
                if agent.wait(timeout=5):
                    raise AssertionError('Agent failed to exit cleanly')
                print('PASS: guest received typed ok, Enter and click/release on OCR word', target)
            finally:
                if agent.poll() is None:
                    agent.kill()


def main(checker, qemu, nasm, *capture):
    with tempfile.TemporaryDirectory() as work, guest(qemu, nasm, Path(work)) as live:
        (w, h), frames, text_screen, stream = live
        report = exercise(checker, (w, h), frames, '--expect-protocol', 'aten',
                          '--expect-size', f'{w}x{h}', '--frame-hashes')
        # Independent oracle for the two guest states, in native QImage ARGB32.
        for key, color in [('firstSha256', 0xff00f800), ('refreshedSha256', 0xff0000f8)]:
            digest = hashlib.sha256(struct.pack('=I', color) * (w*h)).hexdigest()
            if not report['passed'] or report[key] != digest:
                raise AssertionError(report)
        size, pixels = text_screen()
        report = exercise(checker, size, [pixels, pixels], '--ocr')
        if not report['passed'] or report['screenText'].splitlines() != ['System ready', 'Console login:']:
            raise AssertionError(report)
        agent_input(capture, Path(work), stream, size, pixels)
        print('PASS: BIOS text via guest VGA, ATEN decode and OCR:', repr(report['screenText']))
        print(f'PASS: IPMI Get Device ID, QMP space key, {w}x{h} green and blue frames, replay and logout')


if __name__ == '__main__':
    main(*sys.argv[1:])
