"""Test agent OCR and input through Supermicro firmware in the ASPEED QEMU kit."""
import argparse
from contextlib import ExitStack
import hashlib
import json
import os
import select
from pathlib import Path
import subprocess
import tempfile
import time

import supermicro as sm
from asus import launch
from x10 import export_ports

from bridge import command, publish
from initrd import initramfs
from live import running, wait_until
from power import GPIO, RESET, blank, computer, connect

# Observe the Linux evdev stream independently of the remote viewer.
INIT = r"""
printf '\033[0;97;40m\033[2J\033[?25l\033[5;6HSystem ready\033[8;6HConsole login:' >/dev/tty0
echo BOOTED
(
    while true; do
        for drive in /sys/class/block/sr*; do
            [ -r "$drive/device/vendor" ] || continue
            read -r vendor < "$drive/device/vendor"
            [ "$vendor" != QEMU ] || continue
            dev="/dev/${drive##*/}"
            if mount -t iso9660 -o ro "$dev" /media 2>/dev/null; then
                sha256sum /media/verify.bin
                umount /media
                echo ISO_READ
                while [ -b "$dev" ]; do sleep 1; done
                echo ISO_REMOVED
                exit
            fi
        done
        sleep 1
    done
) &
watch() {
    while dd bs=24 count=1 of="/dev/$1" 2>/dev/null; do
        set -- "$1" $(od -An -j16 -tu2 "/dev/$1")
        [ "$#" = 5 ] || break
        case "$2" in
            1|3) echo "INPUT $2 $3 $4" ;;
        esac
    done
}
while true; do
    for event in /sys/class/input/event*; do
        [ -f "$event/device/name" ] || continue
        case "$(cat "$event/device/name")" in
            *"SMCI HID KM"|"HID 0557:2419"|*"virtual_input")
                if [ -e "$event/device/mouse0" ]; then name=mouse; else name=keyboard; fi ;;
            *) continue ;;
        esac
        [ ! -e "/dev/log-$name" ] || continue
        touch "/dev/log-$name"
        watch "log-$name" < "/dev/input/${event##*/}" &
        echo "DEVICE $name"
    done
    sleep 1
done
"""


def run(work, binaries, board, port, ports, gpio, capture, args):
    drivers = ('evdev', 'xhci_pci', 'usbhid', 'hid_generic', 'usb_storage', 'sr_mod', 'isofs')
    payload = os.urandom(64 * 1024)
    (work / 'disc').mkdir()
    (work / 'disc/verify.bin').write_bytes(payload)
    subprocess.run(['xorriso', '-as', 'mkisofs', '-quiet', '-r', '-J',
                    '-o', 'test.iso', 'disc'], cwd=work, check=True)
    initramfs(work, args.busybox, args.release, drivers, INIT)
    serial = work / 'serial'
    boot = ['-kernel', args.kernel.resolve(), '-initrd', 'initrd',
            '-append', 'console=ttyS0 panic=-1 loglevel=4', '-serial', 'file:serial']
    pc = computer(binaries, 'tcg', boot, ports=ports, vga='ast2600')
    with ExitStack() as stack:
        host = stack.enter_context(running(subprocess.Popen(pc, cwd=work, stdin=subprocess.DEVNULL)))
        monitor = connect(stack, host, work / 'pc.qmp')
        command(gpio, 'qom-set', path=GPIO, property='gpioE2', value=True)

        def log():
            return serial.read_text(errors='replace') if serial.exists() else ''

        def frame():
            publish(monitor, work, work / 'frame.rgb')

        wait_until(host, lambda: 'BOOTED' in log(), 60, 'Linux boot')
        frame()
        print(board, 'Linux booted', flush=True)
        client = stack.enter_context(running(subprocess.Popen(
            [capture.resolve(), '--agent', '--host', '127.0.0.1', '--web-port', str(port),
             '--user', 'ADMIN', '--timeout', '150'], cwd=work, text=True,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE)))
        client.stdin.write('ADMIN\n')
        client.stdin.flush()

        def request(**op):
            if op:
                client.stdin.write(json.dumps(op) + '\n')
                client.stdin.flush()
            line = client.stdout.readline()
            if not line:
                raise RuntimeError('Agent disconnected')
            reply = json.loads(line)
            if not reply['ok']:
                raise AssertionError(reply)
            return reply

        print(board, request(), flush=True)
        for _ in range(25):
            frame()
            time.sleep(1)
            result = request(op='ocr', words=True)
            print(board, result['frame'], repr(result['screenText'][:150]), flush=True)
            target = next((w for w in result['words'] if w['text'] == 'System'), None)
            if target and result['canSendInput'] and not result['provisional']:
                break
        else:
            raise AssertionError('No live OCR target')
        if (result['width'], result['height']) != (640, 480):
            raise AssertionError('Unexpected console resolution')
        x = target['x'] + target['width'] // 2
        y = target['y'] + target['height'] // 2
        # Six 8-pixel cells starting at column 6, row 5 (1-based).
        if not (40 <= x < 88 and 76 <= y < 96):
            raise AssertionError(target)
        print(board, 'Target', target, x, y, flush=True)

        def events(kind, code):
            prefix = f'INPUT {kind} {code} '
            return [int(line[len(prefix):]) for line in log().splitlines()
                    if line.startswith(prefix)]

        try:
            wait_until(host, lambda: 'DEVICE keyboard' in log() and 'DEVICE mouse' in log(),
                       30, 'vendor USB devices')
            request(op='type', text='ok')
            request(op='key', key='Enter')
            wait_until(host, lambda: 0 in events(1, 28), 15, 'Enter release')
            keys = [line for line in log().splitlines() if line.startswith('INPUT 1 ')]
            expected = [f'INPUT 1 {code} {value}' for code in (24, 37, 28) for value in (1, 0)]
            if keys != expected:
                raise AssertionError(keys)
            request(op='mouse', action='click', x=x, y=y)
            wait_until(host, lambda: 0 in events(1, 272), 15, 'left button release')
            if events(1, 272) != [1, 0]:
                raise AssertionError('Expected a single left click')
            for axis, pixel, extent in ((0, x, 640), (1, y, 480)):
                values = events(3, axis)
                if not values or abs(values[-1] * extent / 32768 - pixel) > 1:
                    raise AssertionError(f'Axis {axis} missed pixel {pixel}: {values}')
        except (TimeoutError, AssertionError):
            print(log()[-1000:])
            raise
        if board != 'X14':
            request(op='display', mode=444, quality=9, fps=10, fullSeconds=5)
        if not request(op='mount-iso', path='test.iso')['mounted']:
            raise AssertionError('ISO not mounted')
        digest = hashlib.sha256(payload).hexdigest()
        wait_until(host, lambda: 'ISO_READ' in log() and digest in log(), 90, 'guest ISO read')
        if request(op='unmount-iso')['mounted']:
            raise AssertionError('ISO still mounted')
        wait_until(host, lambda: 'ISO_REMOVED' in log(), 60, 'USB CD removal')
        print('PASS', board, 'guest ISO digest and eject', flush=True)

        # Observe the BMC reset output directly, even if the pulse precedes
        # the Redfish response. The PC is disposable and isolated.
        def reset_asserted():
            return not sm.SupermicroButtons.read(gpio) & RESET

        if reset_asserted():
            raise AssertionError('Reset already active')
        client.stdin.write('{"op":"power","action":"reset"}\n')
        client.stdin.flush()
        deadline = time.monotonic() + 30
        seen = False
        response = None
        while time.monotonic() < deadline:
            seen |= reset_asserted()
            if response is None and select.select([client.stdout], [], [], 0)[0]:
                response = request()
            if seen and response:
                break
            time.sleep(0.01)
        expected = 'accepted' if board == 'X14' else 'sent'
        if not seen or not response or response['result'] != expected:
            raise AssertionError(f'Reset GPIO {seen}, reply {response}')
        print('PASS', board, 'power reset signal', flush=True)
        request(op='quit')
        if client.wait(timeout=15):
            raise AssertionError('Agent did not exit cleanly')
        print('PASS', board, 'iKVM OCR, keyboard and USB click', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binaries', type=Path)
    parser.add_argument('board', choices=('X12', 'X13', 'X14'))
    parser.add_argument('archive', type=Path)
    parser.add_argument('--capture', type=Path, required=True)
    parser.add_argument('--kernel', type=Path, required=True)
    parser.add_argument('--busybox', type=Path, required=True)
    parser.add_argument('--release', required=True)
    parser.add_argument('--port', type=int, default=39443)
    args = parser.parse_args()
    binaries = args.binaries.resolve()
    board = args.board
    port = args.port
    if not 1 <= port <= 65535:
        parser.error('Invalid HTTPS port')
    with tempfile.TemporaryDirectory() as tmp, ExitStack() as stack:
        work = Path(tmp)
        sm.prepare(board, args.archive, work / 'flash.bin')
        blank(work)
        # Match the kit's AST2600 wiring. X14 has a larger flash and a
        # different composite HID port. Leave its USB NIC disconnected.
        x14 = board == 'X14'
        ports = {'hid': 6, 'cdrom': 2} if x14 else sm.PORTS
        devices = export_ports([(work / (name + '.sock'), name, p)
                                for name, p in ports.items()])
        vm = stack.enter_context(running(launch(
            binaries, work, '127.0.0.1', port, work / 'frame.rgb', devices,
            flash_model='w25q01jvq' if x14 else None, dedicated_only=x14)))
        gpio = connect(stack, vm, work / 'bmc.qmp')
        for pin in ('gpioH2', 'gpioH3'):
            command(gpio, 'qom-set', path=GPIO, property=pin, value=True)
        command(gpio, 'cont')
        print('Booting', board, flush=True)
        wait_until(vm, lambda: sm.ready(port, 15 if x14 else 4), 360, 'Redfish')
        run(work, binaries, board, port, ports, gpio, args.capture, args)


if __name__ == '__main__':
    main()
