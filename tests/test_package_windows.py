"""Check which Qt suites are executed from the staged Windows package."""
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch


class WindowsPackageTests(unittest.TestCase):
    def test_runs_all_desktop_suites_under_wine(self):
        script = Path(__file__).resolve().parents[1] / 'scripts/package_windows.py'
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / 'bin').mkdir()
            args = [str(script)]
            for option in ('qt', 'openssl', 'build', 'dest'):
                args.extend(['--' + option, work])
            with patch.object(sys, 'argv', args), patch('shutil.copy2'), \
                    patch('subprocess.check_output', return_value=str(script)), \
                    patch('subprocess.run') as run:
                runpy.run_path(str(script))
            suites = {Path(call.args[0][1]).name for call in run.call_args_list
                      if '-o' in call.args[0] and call.args[0][0] == 'wine'}
            self.assertEqual(suites, {'core_tests.exe', 'input_tests.exe', 'ui_tests.exe',
                                      'certificatechain_tests.exe'})
