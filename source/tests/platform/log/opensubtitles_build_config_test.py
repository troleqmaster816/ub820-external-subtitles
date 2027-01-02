"""The OpenSubtitles application API key is injected into the build, never stick config."""
import os
import sys
import tempfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
import build as B  # noqa: E402


def main():
    bad = []
    with tempfile.TemporaryDirectory() as d:
        old_build = B.BUILD
        old_config = B.OPENSUBTITLES_BUILD_CONFIG
        old_key = os.environ.get('OPENSUBTITLES_API_KEY')
        try:
            B.BUILD = Path(d)
            B.OPENSUBTITLES_BUILD_CONFIG = B.BUILD / 'opensubtitles_build_config.h'
            os.environ['OPENSUBTITLES_API_KEY'] = ''
            B.write_opensubtitles_build_config()
            if B.OPENSUBTITLES_BUILD_CONFIG.read_text(encoding='ascii') != \
                    '#define UB_OS_BUILD_API_KEY ""\n':
                bad.append('unset environment key did not produce an empty build key')
            os.environ['OPENSUBTITLES_API_KEY'] = 'fixture_Key-123'
            B.write_opensubtitles_build_config()
            if B.OPENSUBTITLES_BUILD_CONFIG.read_text(encoding='ascii') != \
                    '#define UB_OS_BUILD_API_KEY "fixture_Key-123"\n':
                bad.append('build config did not contain the environment key')
            if os.name != 'nt' and B.OPENSUBTITLES_BUILD_CONFIG.stat().st_mode & 0o777 != 0o600:
                bad.append('build config permissions were not private')
            with mock.patch.object(B.os, 'name', 'nt'), \
                    mock.patch.object(B.os, 'fchmod', create=True) as fchmod:
                B.write_opensubtitles_build_config()
                if fchmod.called:
                    bad.append('Windows build tried to use Unix fchmod')
                with mock.patch.object(B.subprocess, 'run') as run:
                    run.return_value = mock.Mock(returncode=0, stdout='', stderr='')
                    B.run(['echo', 'test'], 'windows-test.log')
                    if run.call_args.args[0] != ['wsl.exe', '-d', 'Ubuntu', '--', 'echo', 'test']:
                        bad.append('Windows build did not use the main branch WSL command')
            for key in ('invalid:key', 'x' * 257):
                os.environ['OPENSUBTITLES_API_KEY'] = key
                try:
                    B.write_opensubtitles_build_config()
                    rejected = False
                except SystemExit as exc:
                    rejected = key not in str(exc)
                if not rejected:
                    bad.append('invalid API key was accepted or included in the error')
        finally:
            B.BUILD = old_build
            B.OPENSUBTITLES_BUILD_CONFIG = old_config
            if old_key is None:
                os.environ.pop('OPENSUBTITLES_API_KEY', None)
            else:
                os.environ['OPENSUBTITLES_API_KEY'] = old_key
    print('opensubtitles_build_config_test ' +
          ('passed' if not bad else 'FAILED: ' + '; '.join(bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
