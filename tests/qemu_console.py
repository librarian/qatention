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

from hardware_fixture import exercise


def command(stream, name, **args):
    stream.write(json.dumps({'execute': name, 'arguments': args}).encode() + b'\n')
    while True:
        reply = json.loads(stream.readline())
        if 'error' in reply:
            raise RuntimeError(reply['error'])
        if 'return' in reply:
            return reply['return']


def screen(stream, path, channel):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        command(stream, 'screendump', filename=str(path))
        magic, dims, maxval, pixels = path.read_bytes().split(b'\n', 3)
        w, h = map(int, dims.split())
        if magic != b'P6' or maxval != b'255' or len(pixels) != w*h*3:
            raise ValueError('invalid QEMU PPM')
        color = pixels[:3]
        if color[channel] >= 248 and sum(color) == color[channel] and pixels == color * (w*h):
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

                    yield size, [green, refreshed]
            finally:
                vm.kill()


def main(checker, qemu, nasm):
    with tempfile.TemporaryDirectory() as work, guest(qemu, nasm, Path(work)) as live:
        (w, h), frames = live
        report = exercise(checker, (w, h), frames, '--expect-protocol', 'aten',
                          '--expect-size', f'{w}x{h}', '--frame-hashes')
        # Independent oracle for the two guest states, in native QImage ARGB32.
        for key, color in [('firstSha256', 0xff00f800), ('refreshedSha256', 0xff0000f8)]:
            digest = hashlib.sha256(struct.pack('=I', color) * (w*h)).hexdigest()
            if not report['passed'] or report[key] != digest:
                raise AssertionError(report)
        print(f'PASS: IPMI Get Device ID, QMP space key, {w}x{h} green and blue frames, replay and logout')


if __name__ == '__main__':
    main(*sys.argv[1:])
