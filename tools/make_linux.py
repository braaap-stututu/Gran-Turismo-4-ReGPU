"""Builds installer/dist/GT4-ReGPU-Linux-<version>.tar.gz: the Windows gt4pc.exe (the 64-bit game) with Microsoft's
d3dcompiler_47.dll, the fonts and docs the Windows release has, linux/play.sh and linux/README-LINUX.md, and the
launcher built for Linux (launcher/GT4Launcher: the same launcher as Windows on WebKitGTK, self-contained, so no
.NET to install; it starts the game through Proton as play.sh does). As the FM2 port's tools/make_linux.py.

Run after installer/build-release.ps1 (it calls this): the game, fonts and docs come from installer/payload.
Left out: the 32-bit game, the OpenXR loaders and Spec II (Windows only).

  make_linux.py <version>
"""
import glob
import io
import os
import shutil
import subprocess
import sys
import tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOP = 'GT4-ReGPU-Linux'


def compiler():
    """Microsoft's redistributable 64-bit d3dcompiler_47.dll from the Windows SDK (its Redist folder)."""
    env = os.environ.get('GT4_D3DCOMPILER')
    if env:
        return env
    for kits in (r'C:\Program Files (x86)\Windows Kits\10', r'C:\Program Files\Windows Kits\10'):
        for path in sorted(glob.glob(os.path.join(kits, 'Redist', 'D3D', 'x64', 'd3dcompiler_47.dll'))):
            return path
    return None


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    version = argv[1]
    payload = os.path.join(ROOT, 'installer', 'payload')
    files = [(os.path.join(payload, 'gt4pc.exe'), 'gt4pc.exe', 0o644)]
    dll = compiler()
    if not dll or not os.path.isfile(dll):
        print('no d3dcompiler_47.dll (Windows SDK Redist\\D3D\\x64, or set GT4_D3DCOMPILER): it is what compiles the shaders under Proton')
        return 1
    files.append((dll, 'd3dcompiler_47.dll', 0o644))
    for sub in ('fonts', 'docs'):
        for path in sorted(glob.glob(os.path.join(payload, sub, '*'))):
            if os.path.isfile(path) and os.path.basename(path) != 'LICENSE-openxr.txt':  # (no OpenXR loader on Linux)
                name = os.path.basename(path)
                files.append((path, ('fonts/' + name) if sub == 'fonts' else name, 0o644))
    rel = os.path.join(ROOT, 'linux')
    files.append((os.path.join(rel, 'play.sh'), 'play.sh', 0o755))
    files.append((os.path.join(rel, 'README-LINUX.md'), 'README-LINUX.md', 0o644))

    launcher = os.path.join(ROOT, 'build', 'launcher-linux')
    # (a fresh folder: publishing again over the last one left out the pages and Photino.Native.so)
    shutil.rmtree(launcher, ignore_errors=True)
    r = subprocess.run(['dotnet', 'publish', os.path.join(ROOT, 'launcher', 'GT4Launcher', 'GT4Launcher.csproj'), '-c', 'Release',
                        '-r', 'linux-x64', '--self-contained', '-p:PublishSingleFile=true', '-p:EnableCompressionInSingleFile=true',
                        '-o', launcher, '--nologo', '-v', 'q'])
    if r.returncode != 0:
        print('dotnet publish of the Linux launcher failed')
        return 1
    for dirpath, _, names in os.walk(launcher):
        for name in sorted(names):
            if name.endswith('.pdb') or name.endswith('.ico'):
                continue
            path = os.path.join(dirpath, name)
            r = os.path.relpath(path, launcher).replace(os.sep, '/')
            files.append((path, 'launcher/' + r, 0o755 if r in ('GT4Launcher', 'Photino.Native.so') else 0o644))
    for path, _, _ in files:
        if not os.path.isfile(path):
            print('missing', path)
            return 1
    for need in ('launcher/GT4Launcher', 'launcher/Photino.Native.so', 'launcher/wwwroot/index.html', 'launcher/wwwroot/app.js'):
        if not any(n == need for _, n, _ in files):
            print('the Linux launcher publish is missing', need)
            return 1

    out = os.path.join(ROOT, 'installer', 'dist', '%s-%s.tar.gz' % (TOP, version))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with tarfile.open(out, 'w:gz') as t:
        def add(name, data, mode):
            info = tarfile.TarInfo(TOP + '/' + name)
            info.size, info.mode = len(data), mode
            t.addfile(info, io.BytesIO(data))
        for path, name, mode in files:
            data = open(path, 'rb').read()
            if name.endswith('.sh'):
                data = data.replace(b'\r\n', b'\n')
            add(name, data, mode)
        # The launcher's installed version: on Linux it can't read gt4pc.exe's version resource.
        add('version.txt', version.encode(), 0o644)
    print('%s: %d files, %.1f MB' % (out, len(files) + 1, os.path.getsize(out) / 1e6))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
