"""The Linux game folder: the Windows gt4pc.exe (the 64-bit game) with Microsoft's d3dcompiler_47.dll, the fonts and
docs the Windows release has, linux/play.sh and linux/README-LINUX.md, and the launcher built for Linux
(launcher/GT4Launcher: the same launcher as Windows on WebKitGTK, self-contained, so no .NET to install; it starts the
game through Proton as play.sh does). As the FM2 port's tools/make_linux.py. Left out: the 32-bit game, the OpenXR
loaders and Spec II (Windows only).

  make_linux.py <version>
      installer/dist/GT4-ReGPU-Linux-<version>.tar.gz, from installer/payload. Run after installer/build-release.ps1
      (it calls this).
  make_linux.py --into DIR [--exe build/linux/gt4pc.exe] [--launcher PUBLISHED_DIR]
      the same files into DIR, a folder to play from: the game built from this checkout (linux/build.sh). What the
      game and the launcher keep there (gt4.ini, memory cards, caches, logs) stays.

Without Microsoft's DLL Wine's own d3dcompiler_47 compiles the shaders, and it can't build them all (the native
renderer fails, the race HUD's numbers are invisible): the DLL is checked before anything is written.
"""
import argparse
import glob
import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOP = 'GT4-ReGPU-Linux'
DLL = 'd3dcompiler_47.dll'
# the docs installer/build-release.ps1 puts in installer/payload/docs, for a folder made without it (--into);
# LICENSE-openxr.txt is left out on Linux either way (no OpenXR loader)
REPO_DOCS = [('README.md', 'README.md'), ('LICENSE', 'LICENSE'), ('gt4.ini.example', 'gt4.ini.example'),
             ('cameras.ini.example', 'cameras.ini.example'), ('docs/MODS.md', 'MODS.md'),
             ('third_party/silent-cheats/LICENSE', 'LICENSE-silent-cheats.txt'),
             ('src/hal/gt4r/LICENSE', 'LICENSE-gt4-revisited.txt'), ('third_party/libchdr/NOTICE.txt', 'LICENSE-libchdr.txt')]
LAUNCHER_NEEDS = ('GT4Launcher', 'Photino.Native.so', 'wwwroot/index.html', 'wwwroot/app.js')
EXECUTABLE = ('GT4Launcher', 'Photino.Native.so')


def compiler():
    """Microsoft's redistributable 64-bit d3dcompiler_47.dll: GT4_D3DCOMPILER, else the one linux/build.sh fetched
    (tools/d3dcompiler/x64), else the Windows SDK's (its Redist folder)."""
    env = os.environ.get('GT4_D3DCOMPILER')
    if env:
        return env
    fetched = os.path.join(ROOT, 'tools', 'd3dcompiler', 'x64', DLL)
    if os.path.isfile(fetched):
        return fetched
    for kits in (r'C:\Program Files (x86)\Windows Kits\10', r'C:\Program Files\Windows Kits\10'):
        for path in sorted(glob.glob(os.path.join(kits, 'Redist', 'D3D', 'x64', DLL))):
            return path
    return None


def compiler_problem(path):
    """Why path is not Microsoft's 64-bit d3dcompiler_47.dll, or None (the launcher's ShaderCompiler.Problem on Linux
    asks the same of the folder it starts)."""
    if not path or not os.path.isfile(path):
        return 'no %s (Windows SDK Redist\\D3D\\x64, linux/build.sh setup, or set GT4_D3DCOMPILER)' % DLL
    with open(path, 'rb') as f:
        head = f.read(4096)
    if head[0x40:0x40 + 16] == b'Wine builtin DLL':
        return '%s is Wine\'s own, not Microsoft\'s: Wine\'s compiler can\'t build all the shaders' % path
    if len(head) < 0x40 or head[:2] != b'MZ':
        return '%s is not a Windows DLL' % path
    pe = int.from_bytes(head[0x3C:0x40], 'little')
    if pe + 6 > len(head) or head[pe:pe + 4] != b'PE\0\0':
        return '%s is not a Windows DLL' % path
    machine = int.from_bytes(head[pe + 4:pe + 6], 'little')
    if machine != 0x8664:
        return '%s is not the 64-bit DLL (machine %#x): the game is 64-bit' % (path, machine)
    return None


def source_version():
    with open(os.path.join(ROOT, 'CMakeLists.txt')) as f:
        m = re.search(r'^project\(gt4pc VERSION ([0-9.]+)', f.read(), re.M)
    return m.group(1) if m else '0.0.0'


def launcher_hash():
    """The launcher's sources (launcher/GT4Launcher without bin/ and obj/), to publish it again only after a change."""
    h = hashlib.sha256()
    base = os.path.join(ROOT, 'launcher', 'GT4Launcher')
    for dirpath, dirs, names in os.walk(base):
        dirs[:] = sorted(d for d in dirs if d not in ('bin', 'obj'))
        for name in sorted(names):
            path = os.path.join(dirpath, name)
            h.update(os.path.relpath(path, base).replace(os.sep, '/').encode() + b'\0')
            with open(path, 'rb') as f:
                h.update(hashlib.sha256(f.read()).digest())
    return h.hexdigest()


def publish_launcher(out, reuse=False):
    """The launcher for linux-x64 into out (dotnet: DOTNET, else on the PATH). reuse: keep out when it was published
    from the same sources."""
    stamp = os.path.join(out, '.source-sha256')
    digest = launcher_hash()
    if reuse and os.path.isfile(os.path.join(out, 'GT4Launcher')) and os.path.isfile(stamp) and open(stamp).read() == digest:
        return True
    # (a fresh folder: publishing again over the last one left out the pages and Photino.Native.so)
    shutil.rmtree(out, ignore_errors=True)
    r = subprocess.run([os.environ.get('DOTNET') or 'dotnet', 'publish', os.path.join(ROOT, 'launcher', 'GT4Launcher', 'GT4Launcher.csproj'),
                        '-c', 'Release', '-r', 'linux-x64', '--self-contained', '-p:PublishSingleFile=true',
                        '-p:EnableCompressionInSingleFile=true', '-o', out, '--nologo', '-v', 'q'])
    if r.returncode != 0:
        print('dotnet publish of the Linux launcher failed')
        return False
    with open(stamp, 'w') as f:
        f.write(digest)
    return True


def launcher_files(launcher):
    files = []
    for dirpath, _, names in os.walk(launcher):
        for name in sorted(names):
            if name.endswith('.pdb') or name.endswith('.ico') or name == '.source-sha256':
                continue
            path = os.path.join(dirpath, name)
            r = os.path.relpath(path, launcher).replace(os.sep, '/')
            files.append((path, 'launcher/' + r, 0o755 if r in EXECUTABLE else 0o644))
    return files


def game_files(exe, dll, fonts, docs, launcher):
    """(source, name in the folder, mode) of everything the Linux game folder holds but version.txt, or a problem."""
    problem = compiler_problem(dll)
    if problem:
        return None, problem
    files = [(exe, 'gt4pc.exe', 0o644), (dll, DLL, 0o644)]
    files += [(p, 'fonts/' + os.path.basename(p), 0o644) for p in sorted(glob.glob(os.path.join(fonts, '*'))) if os.path.isfile(p)]
    files += [(src, name, 0o644) for src, name in docs if name != 'LICENSE-openxr.txt']  # (no OpenXR loader on Linux)
    files.append((os.path.join(ROOT, 'linux', 'play.sh'), 'play.sh', 0o755))
    files.append((os.path.join(ROOT, 'linux', 'README-LINUX.md'), 'README-LINUX.md', 0o644))
    files += launcher_files(launcher)
    for path, _, _ in files:
        if not os.path.isfile(path):
            return None, 'missing %s' % path
    for need in LAUNCHER_NEEDS:
        if not any(n == 'launcher/' + need for _, n, _ in files):
            return None, 'the Linux launcher publish is missing launcher/%s' % need
    return files, None


def data(path, name):
    with open(path, 'rb') as f:
        d = f.read()
    return d.replace(b'\r\n', b'\n') if name.endswith('.sh') else d


def write_tarball(version, files):
    out = os.path.join(ROOT, 'installer', 'dist', '%s-%s.tar.gz' % (TOP, version))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with tarfile.open(out, 'w:gz') as t:
        def add(name, d, mode):
            info = tarfile.TarInfo(TOP + '/' + name)
            info.size, info.mode = len(d), mode
            t.addfile(info, io.BytesIO(d))
        for path, name, mode in files:
            add(name, data(path, name), mode)
        # The launcher's installed version: on Linux it can't read gt4pc.exe's version resource.
        add('version.txt', version.encode(), 0o644)
    print('%s: %d files, %.1f MB' % (out, len(files) + 1, os.path.getsize(out) / 1e6))


def write_into(folder, version, files):
    """files into folder, each replaced whole (a running launcher keeps the copy it opened); the launcher folder holds
    just this publish afterwards. Everything else in folder stays."""
    os.makedirs(folder, exist_ok=True)
    wanted = {name for _, name, _ in files}
    old = os.path.join(folder, 'launcher')
    for dirpath, _, names in os.walk(old):
        for name in names:
            path = os.path.join(dirpath, name)
            if 'launcher/' + os.path.relpath(path, old).replace(os.sep, '/') not in wanted:
                os.remove(path)
    changed = 0
    for path, name, mode in files + [(None, 'version.txt', 0o644)]:
        d = version.encode() if path is None else data(path, name)
        dst = os.path.join(folder, *name.split('/'))
        if os.path.isfile(dst) and os.stat(dst).st_mode & 0o777 == mode:
            with open(dst, 'rb') as f:
                if f.read() == d:
                    continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        tmp = dst + '.new'
        with open(tmp, 'wb') as f:
            f.write(d)
        os.chmod(tmp, mode)
        os.replace(tmp, dst)
        changed += 1
    print('%s: %d files, %d changed' % (folder, len(files) + 1, changed))


def main(argv):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('version', nargs='?')
    p.add_argument('--into')
    p.add_argument('--exe', default=os.path.join(ROOT, 'build', 'linux', 'gt4pc.exe'))
    p.add_argument('--launcher', help='an already published linux-x64 launcher (else dotnet publish)')
    a = p.parse_args(argv[1:])
    if bool(a.version) == bool(a.into):
        p.print_help()
        return 2
    launcher = a.launcher or os.path.join(ROOT, 'build', 'launcher-linux')
    if a.version:
        payload = os.path.join(ROOT, 'installer', 'payload')
        exe, fonts = os.path.join(payload, 'gt4pc.exe'), os.path.join(payload, 'fonts')
        docs = [(path, os.path.basename(path)) for path in sorted(glob.glob(os.path.join(payload, 'docs', '*'))) if os.path.isfile(path)]
    else:
        exe, fonts = a.exe, os.path.join(ROOT, 'assets', 'fonts')
        docs = [(os.path.join(ROOT, src), name) for src, name in REPO_DOCS]
    problem = compiler_problem(compiler())  # (before the launcher's publish, which takes a while)
    if problem:
        print(problem)
        return 1
    if not a.launcher and not publish_launcher(launcher, reuse=bool(a.into)):
        return 1
    files, problem = game_files(exe, compiler(), fonts, docs, launcher)
    if problem:
        print(problem)
        return 1
    if a.version:
        write_tarball(a.version, files)
    else:
        write_into(a.into, source_version(), files)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
