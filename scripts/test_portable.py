"""Smoke-test the single download outside the build tree and Qt SDK."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check_download(binary):
    version = (Path(__file__).resolve().parents[1] / 'VERSION').read_text().strip()
    windows = binary.suffix == '.exe'
    command = ['wine', str(binary)] if windows else [str(binary)]
    env = os.environ.copy()
    for key in ('QT_ROOT_DIR', 'QT_PLUGIN_PATH', 'QML2_IMPORT_PATH', 'QTDIR', 'WINEPATH',
                'LD_LIBRARY_PATH'):
        env.pop(key, None)
    env['QT_QPA_PLATFORM'] = 'offscreen'
    with tempfile.TemporaryDirectory(prefix='portable smoke ') as work:
        def run(*args):
            print('Testing', binary.name, *args, flush=True)
            return subprocess.run([*command, *args], env=env, cwd=work, timeout=90,
                                  stdout=subprocess.PIPE, text=True, check=True).stdout.strip()

        prefix = []
        if not binary.name.startswith('qatention-cli-'):
            run('--smoke-test')
            prefix = ['--capture']
        print(run(*prefix, '--check-native-decoder'))
        actual = run(*prefix, '--version')
        if actual != 'qatention-cli ' + version:
            raise RuntimeError(f'Expected CLI version {version}, received {actual!r}')
        run('--extract', 'unpacked files')
        folder = Path(work) / 'unpacked files'
        if len(list((folder / 'bin/tessdata').glob('*.traineddata'))) != 9:
            raise RuntimeError('Missing OCR models')
        if not (folder / 'licenses/Go.txt').is_file():
            raise RuntimeError('Missing launcher license')


for filename in sys.argv[1:]:
    check_download(Path(filename).resolve())
