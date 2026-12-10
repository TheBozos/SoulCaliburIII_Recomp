"""The release tools (scripts/sc3_build.py, make_release.py, apply_update.py) without game data."""
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
import apply_update
import make_release
import sc3_build

REQUIRED = (
    'SC3 Launcher.exe', 'README.txt', 'CHANGELOG.md', 'recomplauncher.json', 'LICENSES/SoulCaliburIII_Recomp/LICENSE',
    'LICENSES/BozoEngine/LICENSE', 'source/release.ini', 'kit/kit_manifest.json',
    'kit/python/python.exe', 'source/scripts/sc3_build.py', 'source/BozoEngine/CMakeLists.txt',
    'kit/deps/sdl3-src/CMakeLists.txt', 'kit/deps/imgui-src/imgui.cpp',
)
ENGINE = Path(os.environ.get('BOZO_ENGINE_DIR') or ROOT / 'BozoEngine')


def release_zip(path, extra=()):
    with zipfile.ZipFile(path, 'w') as archive:
        for name in REQUIRED:
            archive.writestr('SoulCaliburIII_Recomp/' + name, b'fixture')
        for name, data in extra:
            archive.writestr(name, data)


class BuildTests(unittest.TestCase):
    def test_configure_starts_afresh_after_a_toolchain_change(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            cache = root / 'CMakeCache.txt'
            cache.write_text('CMAKE_HOME_DIRECTORY:INTERNAL=' + sc3_build.ROOT +
                             '\nBOZO_ENGINE_DIR:PATH=engine\nHAVE_XINPUT_H:INTERNAL=\n', encoding='utf-8')
            (root / 'CMakeFiles').mkdir()
            (root / 'CMakeFiles/old-check').write_bytes(b'failed check')
            stamp = root / '.sc3-toolchain-key'
            stamp.write_text('before', encoding='utf-8')
            build = sc3_build.Build.__new__(sc3_build.Build)
            build.cmake_build = folder
            build.disc_dir = folder
            build.args = SimpleNamespace(build_type='Release', debug_info='no')
            build.ffmpeg_root = folder
            build.toolchain_key = lambda: 'after'
            build.tool = lambda name: name
            build.elf = lambda: str(root / 'own-elf')
            build.fetch_args = lambda: []
            commands = []

            def configure(command):
                self.assertFalse(cache.exists())
                self.assertFalse((root / 'CMakeFiles').exists())
                commands.append(command)
            build.run = configure
            build.step_configure()
            self.assertEqual(stamp.read_text(encoding='utf-8').strip(), 'after')
            self.assertIn('-DSC3_WINDOW=ON', commands[0])
            self.assertIn('-DSC3_GUI_SUBSYSTEM=ON', commands[0])
            self.assertIn('-DBOZO_FFMPEG_ROOT=' + folder.replace('\\', '/'), commands[0])

    def test_extract_takes_only_what_the_build_reads(self):
        build = sc3_build.Build.__new__(sc3_build.Build)
        build.state, build.disc_dir = {'boot': 'SLUS_212.16'}, ''
        wanted = [n for n in ('SLUS_212.16', 'SCES_533.12', 'SCKA_200.59', 'ROOT.OLK', 'IRX/CRI_ADXI.IRX', 'IRX/NUSOUND.IRX',
                              'IRX/SDRDRV.IRX', 'IRX\\SDRDRV.IRX', 'MOVIE.AFS', 'BGM.AFS', 'IRX/LIBSD.IRX', 'SYSTEM.CNF')
                  if build.wanted(n)]
        self.assertEqual(wanted, ['SLUS_212.16', 'ROOT.OLK', 'IRX/CRI_ADXI.IRX', 'IRX/NUSOUND.IRX', 'IRX/SDRDRV.IRX',
                                  'IRX\\SDRDRV.IRX'])

    def test_source_cleanup_cannot_escape_the_installation(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / 'source'
            root.mkdir()
            outside = Path(folder) / 'outside'
            outside.mkdir()
            (outside / 'keep.txt').write_bytes(b'outside source')
            (root / 'release_files.txt').write_text('../outside/keep.txt\n', encoding='utf-8')
            with patch.object(sc3_build, 'ROOT', str(root)), self.assertRaises(sc3_build.BuildError):
                sc3_build.remove_stale_sources()
            self.assertEqual((outside / 'keep.txt').read_bytes(), b'outside source')

    def test_update_removes_files_a_release_dropped_and_keeps_player_data(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / 'source'
            root.mkdir()
            (root / 'release_files.txt').write_text('scripts/kept.py\n', encoding='utf-8')
            for name in ('scripts/kept.py', 'scripts/removed.py', 'custom/untouched.txt', 'game/save.dat'):
                file = root / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_bytes(b'player data or source')
            with patch.object(sc3_build, 'ROOT', str(root)):
                sc3_build.remove_stale_sources()
            self.assertFalse((root / 'scripts/removed.py').exists())
            for name in ('scripts/kept.py', 'custom/untouched.txt', 'game/save.dat'):
                self.assertEqual((root / name).read_bytes(), b'player data or source')

    def test_update_never_follows_a_source_directory_link(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / 'source'
            external = Path(folder) / 'external'
            root.mkdir()
            external.mkdir()
            (root / 'scripts').mkdir()
            (root / 'release_files.txt').write_text('scripts/kept.py\n', encoding='utf-8')
            (external / 'keep.txt').write_bytes(b'outside source')
            if sys.platform == 'win32':
                import _winapi
                _winapi.CreateJunction(str(external), str(root / 'scripts/linked'))
            else:
                (root / 'scripts/linked').symlink_to(external, target_is_directory=True)
            with patch.object(sc3_build, 'ROOT', str(root)):
                sc3_build.remove_stale_sources()
            self.assertEqual((external / 'keep.txt').read_bytes(), b'outside source')
            self.assertTrue((root / 'scripts/linked').exists())

    def test_build_dates_future_files_back_to_now_once(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / 'source'
            external = Path(folder) / 'external'
            (root / 'bozo/port').mkdir(parents=True)
            external.mkdir()
            now = sc3_build.time.time() + 60
            future, past = now + 12 * 3600, now - 3600
            for path, when in ((root / 'CMakeLists.txt', future), (root / 'bozo/port/a.cpp', future),
                               (root / 'bozo/port/b.cpp', past), (external / 'keep.txt', future)):
                path.write_bytes(b'x')
                os.utime(path, (when, when))
            os.utime(root / 'bozo', (future, future))
            if sys.platform == 'win32':
                import _winapi
                _winapi.CreateJunction(str(external), str(root / 'linked'))
            else:
                (root / 'linked').symlink_to(external, target_is_directory=True)
            self.assertEqual(sc3_build.clamp_future_mtimes([str(root), str(root / 'bozo')], now), 3)
            for name in ('CMakeLists.txt', 'bozo/port/a.cpp', 'bozo'):
                self.assertEqual(os.stat(root / name).st_mtime, now)
            self.assertEqual(os.stat(root / 'bozo/port/b.cpp').st_mtime, past)
            self.assertEqual(os.stat(external / 'keep.txt').st_mtime, future)
            stamp = sc3_build.tree_stamp(str(root), sc3_build.SOURCE_EXTS)
            self.assertEqual(sc3_build.clamp_future_mtimes([str(root)], now), 0)
            self.assertEqual(sc3_build.tree_stamp(str(root), sc3_build.SOURCE_EXTS), stamp)

    @staticmethod
    def release_source(folder, files):
        root = Path(folder) / 'source'
        for name, data in files.items():
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_bytes(data)
        (root / 'release_files.txt').write_text(''.join(n + '\n' for n in sorted(files)) + 'release_files.txt\n',
                                                encoding='utf-8')
        return root

    @staticmethod
    def date(root, ns):
        for p in root.rglob('*'):
            if p.is_file():
                os.utime(p, ns=(ns, ns))

    @staticmethod
    def settle(root, out, now, kit=None):
        with patch.object(sc3_build, 'ROOT', str(root)), redirect_stdout(io.StringIO()):
            sc3_build.settle_source_times(str(out), kit, now_ns=now)

    def test_update_over_a_newer_build_dates_changed_files_now_and_restores_the_others(self):
        built, commit, now = 1_800_000_000 * 10**9, 1_799_990_000 * 10**9, 1_800_100_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            root = self.release_source(folder, {'bozo/port/same.cpp': b'same', 'bozo/port/fixed.cpp': b'old',
                                                'BozoEngine/.release': b'0.1.0', 'BozoEngine/runtime/gs.cpp': b'old'})
            kit = Path(folder) / 'kit'
            (kit / 'deps/sdl3-src').mkdir(parents=True)
            (kit / 'deps/sdl3-src/SDL.c').write_bytes(b'old')
            (kit / 'deps/imgui-src').mkdir()
            (kit / 'deps/imgui-src/imgui.cpp').write_bytes(b'same')
            self.date(root, built - 10**12)
            self.date(kit, built - 10**12)
            out = Path(folder) / 'work'
            out.mkdir()
            self.settle(root, out, built, str(kit))
            for name, data in (('bozo/port/fixed.cpp', b'new'), ('bozo/port/added.cpp', b'added'),
                               ('BozoEngine/.release', b'0.1.1'), ('BozoEngine/runtime/gs.cpp', b'new')):
                (root / name).write_bytes(data)
            with open(root / 'release_files.txt', 'a', encoding='utf-8') as f:
                f.write('bozo/port/added.cpp\n')
            (kit / 'deps/sdl3-src/SDL.c').write_bytes(b'new')
            self.date(root, commit)
            self.date(kit, commit)
            self.settle(root, out, now, str(kit))
            for p in (root / 'bozo/port/same.cpp', kit / 'deps/imgui-src/imgui.cpp'):
                self.assertEqual(p.stat().st_mtime_ns, built - 10**12)
            for name in ('bozo/port/fixed.cpp', 'bozo/port/added.cpp', 'BozoEngine/.release', 'BozoEngine/runtime/gs.cpp'):
                self.assertEqual((root / name).stat().st_mtime_ns, now)
            self.assertEqual((kit / 'deps/sdl3-src/SDL.c').stat().st_mtime_ns, now)
            record = json.loads((out / sc3_build.SOURCE_TIMES).read_text(encoding='utf-8'))
            self.assertIn('source/BozoEngine/runtime/gs.cpp', record)
            self.assertIn('deps/sdl3-src/SDL.c', record)
            self.settle(root, out, now + 10**9, str(kit))
            self.assertEqual(json.loads((out / sc3_build.SOURCE_TIMES).read_text(encoding='utf-8')), record)
            self.assertEqual((root / 'bozo/port/same.cpp').stat().st_mtime_ns, built - 10**12)
            self.assertEqual((root / 'bozo/port/fixed.cpp').stat().st_mtime_ns, now)

    def test_a_coarse_file_system_records_the_time_it_kept(self):
        commit, now = 1_799_990_000 * 10**9, 1_800_100_000 * 10**9 + 123_456_789
        utime = os.utime

        def coarse(path, ns):
            utime(path, ns=tuple(t - t % (2 * 10**9) for t in ns))
        with tempfile.TemporaryDirectory() as folder:
            root = self.release_source(folder, {'bozo/port/a.cpp': b'a'})
            self.date(root, commit)
            out = Path(folder) / 'work'
            (out / 'build').mkdir(parents=True)
            (out / 'build/build.ninja').write_bytes(b'')
            with patch.object(sc3_build.os, 'utime', coarse):
                self.settle(root, out, now)
                kept = (root / 'bozo/port/a.cpp').stat().st_mtime_ns
                with patch.object(sc3_build, 'sha1_file', side_effect=AssertionError('hashed again')):
                    self.settle(root, out, now + 10**9)
            self.assertEqual((root / 'bozo/port/a.cpp').stat().st_mtime_ns, kept)

    def test_a_corrupt_record_or_a_missing_file_is_not_an_error(self):
        commit, now = 1_799_990_000 * 10**9, 1_800_100_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            root = self.release_source(folder, {'bozo/port/a.cpp': b'a', 'bozo/port/gone.cpp': b'g'})
            (root / 'bozo/port/gone.cpp').unlink()
            self.date(root, commit)
            out = Path(folder) / 'work'
            (out / 'build').mkdir(parents=True)
            (out / 'build/build.ninja').write_bytes(b'')
            (out / sc3_build.SOURCE_TIMES).write_text('{not json', encoding='utf-8')
            self.settle(root, out, now)
            self.assertEqual((root / 'bozo/port/a.cpp').stat().st_mtime_ns, now)
            record = json.loads((out / sc3_build.SOURCE_TIMES).read_text(encoding='utf-8'))
            self.assertNotIn('source/bozo/port/gone.cpp', record)

    def test_a_file_it_cannot_date_is_skipped(self):
        commit, now = 1_799_990_000 * 10**9, 1_800_100_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            root = self.release_source(folder, {'bozo/port/a.cpp': b'a'})
            self.date(root, commit)
            out = Path(folder) / 'work'
            (out / 'build').mkdir(parents=True)
            (out / 'build/build.ninja').write_bytes(b'')
            with patch.object(sc3_build.os, 'utime', side_effect=PermissionError('not yours')):
                self.settle(root, out, now)
            self.assertEqual((root / 'bozo/port/a.cpp').stat().st_mtime_ns, commit)

    @unittest.skipIf(os.name == 'nt', 'symbolic links need privileges on Windows')
    def test_a_linked_file_is_not_followed(self):
        commit, now = 1_799_990_000 * 10**9, 1_800_100_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            outside = Path(folder) / 'outside.c'
            outside.write_bytes(b'x')
            os.utime(outside, ns=(commit, commit))
            root = self.release_source(folder, {'bozo/port/a.cpp': b'a'})
            kit = Path(folder) / 'kit'
            (kit / 'deps').mkdir(parents=True)
            (kit / 'deps/link.c').symlink_to(outside)
            out = Path(folder) / 'work'
            (out / 'build').mkdir(parents=True)
            (out / 'build/build.ninja').write_bytes(b'')
            self.settle(root, out, now, str(kit))
            self.assertEqual(outside.stat().st_mtime_ns, commit)

    def test_first_build_keeps_past_times_and_dates_future_ones_now(self):
        now = 1_800_000_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            root = self.release_source(folder, {'bozo/port/a.cpp': b'a', 'CMakeLists.txt': b'project'})
            self.date(root, now - 10**12)
            os.utime(root / 'CMakeLists.txt', ns=(now + 3 * 3600 * 10**9,) * 2)
            out = Path(folder) / 'work'
            out.mkdir()
            self.settle(root, out, now)
            self.assertEqual((root / 'bozo/port/a.cpp').stat().st_mtime_ns, now - 10**12)
            self.assertEqual((root / 'CMakeLists.txt').stat().st_mtime_ns, now)

    def test_update_without_a_record_over_a_build_dates_everything_now(self):
        commit, now = 1_799_990_000 * 10**9, 1_800_100_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            root = self.release_source(folder, {'bozo/port/a.cpp': b'a'})
            self.date(root, commit)
            out = Path(folder) / 'work'
            (out / 'build').mkdir(parents=True)
            (out / 'build/build.ninja').write_bytes(b'')
            self.settle(root, out, now)
            self.assertEqual((root / 'bozo/port/a.cpp').stat().st_mtime_ns, now)

    def test_a_checkout_keeps_its_times(self):
        now = 1_800_000_000 * 10**9
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / 'source'
            root.mkdir()
            (root / 'CMakeLists.txt').write_bytes(b'project')
            os.utime(root / 'CMakeLists.txt', ns=(now - 10**12,) * 2)
            self.settle(root, Path(folder), now)
            self.assertEqual((root / 'CMakeLists.txt').stat().st_mtime_ns, now - 10**12)
            self.assertFalse((Path(folder) / sc3_build.SOURCE_TIMES).exists())

    def disc_folder(self, folder, name, data=b'elf'):
        (Path(folder) / name).write_bytes(data)
        build = sc3_build.Build.__new__(sc3_build.Build)
        build.args, build.state, build.disc_dir = SimpleNamespace(disc=folder), {}, str(Path(folder) / 'work')
        return build

    @staticmethod
    def releases_with(what, digest):
        return tuple(r._replace(sha1=digest) if what in (r.boot, r.what) else r for r in sc3_build.RELEASES)

    def test_verify_takes_the_european_disc_and_its_recomp_inputs(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SCES_533.12')
            digest = sc3_build.hashlib.sha1(b'elf').hexdigest()
            releases = self.releases_with('SCES_533.12', digest)
            with patch.object(sc3_build, 'RELEASES', releases), redirect_stdout(io.StringIO()):
                self.assertEqual(build.step_verify(), 'SCES_533.12')
                self.assertEqual(build.boot(), 'SCES_533.12')
                self.assertEqual(build.elf(), str(Path(folder) / 'work' / 'SCES_533.12'))
                self.assertEqual(build.symbol_map(), str(ROOT / 'recomp' / 'pal' / 'sc3_symbols.txt'))
                self.assertTrue(build.wanted('SCES_533.12'))
                self.assertFalse(build.wanted('SLUS_212.16'))

    def test_verify_takes_a_disc_booting_sces_533_13_as_its_sces_533_12(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SCES_533.13')
            digest = sc3_build.hashlib.sha1(b'elf').hexdigest()
            releases = self.releases_with('Resurrected Arcade Edition v0.2 (SCES-53312, a fan mod)', digest)
            with patch.object(sc3_build, 'RELEASES', releases), redirect_stdout(io.StringIO()):
                self.assertEqual(build.step_verify(), 'SCES_533.12')
                self.assertEqual(build.release().what, 'Resurrected Arcade Edition v0.2 (SCES-53312, a fan mod)')
                self.assertEqual(build.elf(), str(Path(folder) / 'work' / 'SCES_533.12'))
                self.assertTrue(build.wanted('SCES_533.13'))
                self.assertTrue(build.wanted('SCES_533.12'))

    def test_verify_takes_the_korean_disc_and_its_recomp_inputs(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SCKA_200.59')
            digest = sc3_build.hashlib.sha1(b'elf').hexdigest()
            releases = self.releases_with('SCKA_200.59', digest)
            with patch.object(sc3_build, 'RELEASES', releases), redirect_stdout(io.StringIO()):
                self.assertEqual(build.step_verify(), 'SCKA_200.59')
                self.assertEqual(build.boot(), 'SCKA_200.59')
                self.assertEqual(build.elf(), str(Path(folder) / 'work' / 'SCKA_200.59'))
                self.assertEqual(build.symbol_map(), str(ROOT / 'recomp' / 'kor' / 'sc3_symbols.txt'))
                self.assertTrue(build.wanted('SCKA_200.59'))
                self.assertFalse(build.wanted('SLUS_212.16'))
                self.assertFalse(build.wanted('SCES_533.12'))

    def test_verify_tells_the_arcade_edition_from_the_usa_disc(self):
        digest = sc3_build.hashlib.sha1(b'elf').hexdigest()
        for patched, what in (('Arcade Edition v1.20 (SLUS-21216, a fan mod)', 'Arcade Edition'),
                              ('USA disc (SLUS-21216)', 'USA disc')):
            with tempfile.TemporaryDirectory() as folder, self.subTest(what):
                build = self.disc_folder(folder, 'SLUS_212.16')
                with patch.object(sc3_build, 'RELEASES', self.releases_with(patched, digest)), \
                        redirect_stdout(io.StringIO()):
                    self.assertEqual(build.step_verify(), 'SLUS_212.16')
                    self.assertEqual(build.state['elf_sha1'], digest)
                    self.assertIn(what, build.release().what)
                    self.assertEqual(build.symbol_map(), str(ROOT / 'recomp' / 'sc3_symbols.txt'))

    def test_a_work_folder_verified_before_releases_had_a_sha1_builds_the_usa_disc(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SLUS_212.16')
            build.state = {'boot': 'SLUS_212.16'}
            self.assertEqual(build.release().what, 'USA disc (SLUS-21216)')

    def test_check_answers_the_arcade_edition_by_name(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / 'SLUS_212.16').write_bytes(b'elf')
            releases = self.releases_with('Arcade Edition v1.20 (SLUS-21216, a fan mod)',
                                          sc3_build.hashlib.sha1(b'elf').hexdigest())
            with patch.object(sc3_build, 'RELEASES', releases), redirect_stdout(io.StringIO()) as printed:
                self.assertEqual(sc3_build.check_disc(folder), 0)
            self.assertIn('OK Arcade Edition v1.20', printed.getvalue())

    def test_extract_replaces_the_other_releases_elf_of_the_same_size(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SLUS_212.16', b'elf')
            work = Path(build.disc_dir)
            work.mkdir()
            (work / 'SLUS_212.16').write_bytes(b'usa')
            build.state = {'boot': 'SLUS_212.16', 'elf_sha1': sc3_build.hashlib.sha1(b'elf').hexdigest()}
            releases = self.releases_with('Arcade Edition v1.20 (SLUS-21216, a fan mod)',
                                          sc3_build.hashlib.sha1(b'elf').hexdigest())
            with patch.object(sc3_build, 'RELEASES', releases), redirect_stdout(io.StringIO()):
                build.extract_files(folder)
            self.assertEqual((work / 'SLUS_212.16').read_bytes(), b'elf')

    def test_verify_names_the_usa_disc_for_a_slus_neither_release_has(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SLUS_212.16')
            with self.assertRaises(sc3_build.BuildError) as raised:
                build.step_verify()
            self.assertIn('expected 9bbb67a70137052931bc245855eedeee6bbe5b49', str(raised.exception))
            self.assertIn('USA disc (SLUS-21216)', str(raised.exception))

    def test_verify_names_the_disc_a_damaged_copy_should_be(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SCES_533.12')
            with self.assertRaises(sc3_build.BuildError) as raised:
                build.step_verify()
            self.assertIn('SHA-1', str(raised.exception))
            self.assertIn('SCES-53312', str(raised.exception))

    def test_verify_refuses_another_release(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SLES_533.70')
            with self.assertRaises(sc3_build.BuildError) as raised:
                build.step_verify()
            self.assertIn('boots SLES_533.70', str(raised.exception))
            self.assertIn('SLUS-21216', str(raised.exception))
            self.assertIn('SCES-53312', str(raised.exception))
            self.assertIn('SCKA-20059', str(raised.exception))

    def test_verify_names_another_korean_release(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'SCKA_200.99')
            with self.assertRaises(sc3_build.BuildError) as raised:
                build.step_verify()
            self.assertIn('boots SCKA_200.99', str(raised.exception))
            self.assertIn('SCKA-20059', str(raised.exception))

    def test_a_work_folder_without_a_verify_record_builds_the_extracted_disc(self):
        with tempfile.TemporaryDirectory() as folder:
            build = self.disc_folder(folder, 'ignored')
            Path(build.disc_dir).mkdir()
            (Path(build.disc_dir) / 'SCES_533.12').write_bytes(b'')
            self.assertEqual(build.boot(), 'SCES_533.12')

    @unittest.skipUnless((ENGINE / 'tools/native_pack/ps2_disc.py').is_file(), 'no BozoEngine checkout')
    def test_check_refuses_a_file_that_is_not_a_disc(self):
        with tempfile.TemporaryDirectory() as folder:
            image = Path(folder) / 'zeros.iso'
            image.write_bytes(bytes(1 << 20))
            out = subprocess.run([sys.executable, '-I', str(ROOT / 'scripts/sc3_build.py'), '--engine', str(ENGINE),
                                  '--check', '--disc', str(image)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 universal_newlines=True)
            self.assertEqual(out.returncode, 1)
            self.assertIn('ERROR verify', out.stdout)
            self.assertIn('is not an ISO9660 disc image', out.stdout)


class ReleaseTests(unittest.TestCase):
    def test_source_export_drains_archive_padding_before_waiting(self):
        with tempfile.TemporaryDirectory() as folder:
            base = Path(folder)
            archive = base / 'source.tar'
            content = b'native source archive\n'
            with tarfile.open(archive, 'w') as tar:
                entry = tarfile.TarInfo('source.txt')
                entry.size = len(content)
                tar.addfile(entry, io.BytesIO(content))
            producer = base / 'producer.py'
            producer.write_text('import sys\nfrom pathlib import Path\n'
                                'sys.stdout.buffer.write(Path(sys.argv[1]).read_bytes())\n'
                                'sys.stdout.buffer.write(bytes(1048576))\n', encoding='utf-8')
            command = [sys.executable, str(producer), str(archive)]
            code = ('import sys; sys.path.insert(0, %r); import make_release; '
                    'make_release.extract_tar_stream(%r, %r, %r)' %
                    (str(ROOT / 'scripts'), command, str(base / 'out'), folder))
            subprocess.run([sys.executable, '-c', code], check=True, timeout=15)
            self.assertEqual((base / 'out/source.txt').read_bytes(), content)

    def test_release_zip_has_one_folder_and_the_files_a_release_needs(self):
        with tempfile.TemporaryDirectory() as folder:
            good = Path(folder) / 'good.zip'
            release_zip(good)
            self.assertEqual(make_release.verify_zip(good), [])
            other = Path(folder) / 'other.zip'
            release_zip(other, [('SoulCaliburIII_Recomp-0.1.0-bozo/README.txt', b'x')])
            self.assertTrue(any('top folders' in p for p in make_release.verify_zip(other)))

    def test_release_rejects_game_files(self):
        with tempfile.TemporaryDirectory() as folder:
            cases = [('SoulCaliburIII_Recomp/source/hidden.dat', b'\x7fELF' + b'\0' * 100, 'an ELF file'),
                     ('SoulCaliburIII_Recomp/game/SLUS_212.16', b'x', 'named like a file of the game'),
                     ('SoulCaliburIII_Recomp/source/SCKA_200.59', b'x', 'named like a file of the game'),
                     ('SoulCaliburIII_Recomp/source/packs/sc3_meshes.pack', b'x', 'named like a file of the game'),
                     ('SoulCaliburIII_Recomp/source/PS2Recomp/runtime.cpp', b'x', 'PS2Recomp')]
            for name, data, problem in cases:
                path = Path(folder) / 'bad.zip'
                release_zip(path, [(name, data)])
                self.assertTrue(any(problem in p for p in make_release.verify_zip(path)), name)

    def test_update_refuses_a_zip_of_another_layout(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'other.zip'
            with zipfile.ZipFile(path, 'w') as archive:
                archive.writestr('TMB_Recomp_Bozo/SC3 Launcher.exe', b'x')
            archive = apply_update.Archive(str(path))
            with self.assertRaises(apply_update.UpdateError):
                apply_update.checked_names(archive, '0.1.0')
            archive.close()

    def linux_release(self, folder, extra=()):
        stage = Path(folder) / 'stage'
        for name in make_release.LINUX_REQUIRED:
            file = stage / name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(b'\x7fELF launcher' if name == 'sc3-launcher' else b'version = 0.1.1\n')
        (stage / 'sc3-launcher').chmod(0o755)
        for name, data in extra:
            (stage / name).parent.mkdir(parents=True, exist_ok=True)
            (stage / name).write_bytes(data)
        path = Path(folder) / 'SoulCaliburIII_Recomp-0.1.1-linux.tar.gz'
        make_release.tar_dir(str(stage), str(path), 'SoulCaliburIII_Recomp', 1700000000)
        return path

    def test_linux_release_has_one_folder_the_launcher_and_no_other_elf(self):
        with tempfile.TemporaryDirectory() as folder:
            good = self.linux_release(folder)
            self.assertEqual(make_release.verify_tar(str(good)), [])
            with tarfile.open(good) as tf:
                if sys.platform != 'win32':
                    self.assertEqual(tf.getmember('SoulCaliburIII_Recomp/sc3-launcher').mode, 0o755)
                self.assertEqual(tf.getmember('SoulCaliburIII_Recomp/README.txt').mode, 0o644)
            bad = self.linux_release(folder, [('source/tool', b'\x7fELF other'), ('game/SLUS_212.16', b'x')])
            problems = make_release.verify_tar(str(bad))
            self.assertTrue(any('source/tool: an ELF file' in p for p in problems), problems)
            self.assertTrue(any('SLUS_212.16' in p for p in problems), problems)

    def test_linux_release_is_reproducible(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            self.assertEqual(self.linux_release(a).read_bytes(), self.linux_release(b).read_bytes())

    def test_update_installs_a_linux_release_with_its_launcher_executable(self):
        with tempfile.TemporaryDirectory() as folder:
            path = self.linux_release(folder)
            make_release.write_sha256(str(path))
            install = Path(folder) / 'install'
            (install / 'game').mkdir(parents=True)
            (install / 'game/keep.txt').write_bytes(b'player')
            out = subprocess.run([sys.executable, '-I', str(ROOT / 'scripts/apply_update.py'), '--zip', str(path),
                                  '--sha256', str(path) + '.sha256', '--version', '0.1.1', '--install', str(install),
                                  '--keep-zip'], stdout=subprocess.PIPE, universal_newlines=True)
            self.assertEqual(out.returncode, 0, out.stdout)
            self.assertIn('done 0.1.1', out.stdout)
            self.assertTrue(os.access(install / 'sc3-launcher', os.X_OK) or sys.platform == 'win32')
            self.assertEqual((install / 'game/keep.txt').read_bytes(), b'player')

    def test_update_refuses_a_link_in_a_linux_release(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'linked.tar.gz'
            with tarfile.open(path, 'w:gz') as tf:
                link = tarfile.TarInfo('SoulCaliburIII_Recomp/source/escape')
                link.type, link.linkname = tarfile.SYMTYPE, '/etc'
                tf.addfile(link)
            with self.assertRaises(apply_update.UpdateError):
                apply_update.Archive(str(path))


class LinuxBuildTests(unittest.TestCase):
    def test_missing_tools_are_named_with_the_distribution_command(self):
        with patch.object(sc3_build.shutil, 'which', lambda name, **_k: None if name == 'ninja' else '/usr/bin/' + name), \
                patch.object(sc3_build.subprocess, 'run', lambda cmd, **_k: SimpleNamespace(
                    returncode=1 if cmd[-1] in ('libswscale', 'x11', 'wayland-client') else 0)):
            missing = sc3_build.linux_missing()
        self.assertEqual(missing, ['ninja', 'FFmpeg (libswscale)', 'X11 or Wayland (x11 or wayland-client)'])
        with patch.object(sc3_build, 'linux_family', lambda: 'fedora'):
            self.assertIn('sudo dnf install', sc3_build.linux_missing_message(missing))
        with patch.object(sc3_build, 'linux_family', lambda: None):
            self.assertIn('sudo apt install', sc3_build.linux_missing_message(missing))

    def test_a_linux_kit_gives_the_libraries_sources_and_keeps_the_system_toolchain(self):
        with tempfile.TemporaryDirectory() as folder:
            kit = Path(folder) / 'kit'
            (kit / 'deps').mkdir(parents=True)
            (kit / 'kit_manifest.json').write_text('{"platform": "linux"}')
            args = SimpleNamespace(out=str(Path(folder) / 'out'), game=None, toolchain=None, fetch_cache=None,
                                   debug_info=None, kit=str(kit), no_kit=False)
            build = sc3_build.Build(args)
            self.assertEqual(build.kit, str(kit))
            self.assertIsNone(args.toolchain)
            self.assertIsNone(build.ffmpeg_root)
            self.assertEqual(args.fetch_cache, str(kit / 'deps'))


class RecompLauncherTests(unittest.TestCase):
    """recomplauncher.json (RecompLauncher's manifest, recomplauncher.com/sdk) and what it runs. Adapted from
    DC_Recomp's (TheBozos/DC_Recomp#67)."""

    def manifest(self):
        return json.loads((ROOT / 'recomplauncher.json').read_text(encoding='utf-8'))

    def test_progress_lines_follow_the_steps(self):
        self.assertEqual(sc3_build.progress_line(('PROGRESS', 'verify', '1/8', 'Checking the disc')),
                         'progress 0.000 Checking the disc')
        before = sum(sc3_build.STEP_WEIGHTS[s] for s in sc3_build.STEPS[:sc3_build.STEPS.index('packs')])
        half = (before + sc3_build.STEP_WEIGHTS['packs'] / 2) / sum(sc3_build.STEP_WEIGHTS.values())
        self.assertEqual(sc3_build.progress_line(('PERCENT', 'packs', 50)),
                         'progress %.3f Converting textures and models (50%%)' % half)
        for other in (('SKIP', 'verify', '1/8'), ('DONE', 'stage', '8/8', 1.0), ('INFO', 'total', '1 s'),
                      ('ERROR', 'compile', 'x')):
            self.assertIsNone(sc3_build.progress_line(other))
        self.assertEqual(set(sc3_build.STEP_WEIGHTS), set(sc3_build.STEPS))
        shares = []
        for step in sc3_build.STEPS:
            for parts in (('PROGRESS', step, '', ''), ('PERCENT', step, 37), ('PERCENT', step, 100)):
                shares.append(float(sc3_build.progress_line(parts).split()[1]))
        self.assertEqual(shares, sorted(shares))
        self.assertTrue(0 <= shares[0] and shares[-1] < 1)

    def test_the_weights_are_the_launchers(self):
        text = (ROOT / 'launcher' / 'src' / 'build_model.cpp').read_text(encoding='utf-8')
        launcher = {k: int(v) for k, v in re.findall(r'\{"([a-z]+)", (\d+)\}', text)}
        self.assertEqual(sc3_build.STEP_WEIGHTS, launcher)

    def test_a_missing_disc_says_why_and_an_earlier_build_keeps_one(self):
        with tempfile.TemporaryDirectory() as folder:
            def run(*extra):
                return subprocess.run([sys.executable, '-I', '-X', 'utf8', str(ROOT / 'scripts' / 'sc3_build.py'),
                                       '--out', str(Path(folder) / 'build'), '--game', str(Path(folder) / 'game')]
                                      + list(extra), capture_output=True, text=True, encoding='utf-8')
            r = run('--progress-lines')
            self.assertEqual(r.returncode, 1)
            self.assertIn('ERROR verify no disc image given', r.stdout.strip().splitlines()[-1])

    @unittest.skipUnless((ENGINE / 'tools/native_pack/ps2_disc.py').is_file(), 'no BozoEngine checkout')
    def test_the_disc_kept_by_an_earlier_build_is_the_default(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / 'game').mkdir()
            (Path(folder) / 'game' / 'disc.iso').write_bytes(b'\0' * 65536)
            r = subprocess.run([sys.executable, '-I', '-X', 'utf8', str(ROOT / 'scripts' / 'sc3_build.py'), '--engine',
                                str(ENGINE), '--out', str(Path(folder) / 'build'), '--game', str(Path(folder) / 'game'),
                                '--check'], capture_output=True, text=True, encoding='utf-8')
            self.assertEqual(r.returncode, 1)
            self.assertIn('ERROR verify', r.stdout)
            self.assertNotIn('no disc image given', r.stdout)

    def test_manifest_runs_what_the_release_ships(self):
        m = self.manifest()
        self.assertEqual(m['format'], 1)
        disc = m['inputs'][0]
        self.assertEqual(disc['id'], 'game')
        serials = {re.search(r'[A-Z]{4}-\d{5}', r.what).group() for r in sc3_build.RELEASES}
        self.assertEqual(set(disc['check']['ids']), serials)
        prepare, start = m['prepare'], m['start']
        self.assertEqual(prepare['program'], ['kit/python/python.exe', 'kit/python3'])
        self.assertIn('kit/python/python.exe', REQUIRED)
        self.assertIn('kit/python3', make_release.LINUX_REQUIRED)
        self.assertIn('{install}/source/scripts/sc3_build.py', prepare['args'])
        self.assertIn('source/scripts/sc3_build.py', REQUIRED)
        # The disc as one argument: RecompLauncher leaves it out when the player's copy is gone (keeps_copy).
        self.assertTrue(prepare['keeps_copy'])
        self.assertEqual([a for a in prepare['args'] if '{input:game}' in a], ['--disc={input:game}'])
        help_text = subprocess.run([sys.executable, '-I', str(ROOT / 'scripts' / 'sc3_build.py'), '--help'],
                                   capture_output=True, text=True, check=True).stdout
        for flag in (a.split('=', 1)[0] for a in prepare['args'] if a.startswith('--')):
            self.assertIn(flag, help_text)
        self.assertIn('--progress-lines', prepare['args'])
        self.assertEqual(prepare['done'], ['{install}/game/built_from.ini'])
        # The folder the build stages into, and the ELF's region-free name in it.
        self.assertEqual(prepare['args'][prepare['args'].index('--game') + 1], '{install}/game')
        self.assertEqual(start['program'], ['game/' + sc3_build.GAME_EXE + '.exe', 'game/' + sc3_build.GAME_EXE])
        self.assertEqual(start['args'], ['--elf', '{install}/game/' + sc3_build.BOOT_COPY, '--iso',
                                         '{install}/game/disc.iso'])
        # Everything the game writes (cards, settings, logs, save states) in RecompLauncher's {data}.
        self.assertEqual(start['env'], {'PS2X_USER_DIR': '{data}'})
        self.assertEqual(m['saves'], ['{data}/mc0', '{data}/mc1', '{data}/arcade-edition/mc0', '{data}/arcade-edition/mc1',
                                      '{data}/resurrected-arcade-edition/mc0', '{data}/resurrected-arcade-edition/mc1'])

    def test_settings_are_keys_the_game_reads(self):
        m = self.manifest()
        files = {c.get('id', 'video'): c['file'][0]['path'] for c in m['config']}
        self.assertEqual(files, {'video': '{data}/video.ini', 'sc3': '{data}/sc3.ini'})
        sc3_ini = set(re.findall(r'<< "([a-z]+) = "', (ROOT / 'bozo' / 'sc3_settings.cpp').read_text(encoding='utf-8')))
        self.assertEqual(sc3_ini, {'deflicker', 'mipmaps', 'language'})
        video_source = ENGINE / 'runtime' / 'app' / 'video_settings.cpp'
        video_keys = (set(re.findall(r'name == "([a-z_]+)"', video_source.read_text(encoding='utf-8')))
                      if video_source.is_file() else None)
        written = {'video': video_keys, 'sc3': sc3_ini}
        ids = [s['id'] for s in m['settings']]
        self.assertEqual(len(ids), len(set(ids)))
        for setting in m['settings']:
            keys = set(setting['defaults'])
            for choice in setting['choices']:
                self.assertEqual(set(choice['set']), keys, setting['id'])
            for key in keys:
                section, name = key.split('/')
                self.assertEqual(section, setting.get('in', 'video'), setting['id'])
                if written[section] is not None:
                    self.assertIn(name, written[section])
            values = [c['set'][k] for c in setting['choices'] for k in keys]
            self.assertEqual(len(values), len(set(values)), setting['id'])
            self.assertIn(setting['defaults'], [c['set'] for c in setting['choices']], setting['id'])

    def test_exit_codes_explain_what_the_game_returns(self):
        # sc3 returns 0 on a quit, 1 on a FAULT end, 2 when its files are missing, 3 when the window or OpenGL fails.
        codes = self.manifest()['exit_codes']
        self.assertEqual(set(codes), {'0', '1', '2', '3'})
        self.assertEqual(codes['0'], 'ok')
        for code, message in codes.items():
            self.assertTrue(code.isdigit())
            self.assertTrue(message.strip())

    def test_release_zip_carries_the_manifest_at_its_top(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'no_manifest.zip'
            with zipfile.ZipFile(path, 'w') as archive:
                for name in REQUIRED:
                    if name != 'recomplauncher.json':
                        archive.writestr('SoulCaliburIII_Recomp/' + name, b'fixture')
            self.assertIn('SoulCaliburIII_Recomp/recomplauncher.json is missing', make_release.verify_zip(str(path)))


if __name__ == '__main__':
    unittest.main()
