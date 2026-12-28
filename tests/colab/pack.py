#!/usr/bin/env python3
# Pack punkray-cuda and comparison scenes for a Colab VM (README.md).
#   pack.py OUT.tar.gz --bin BUILD/punkray-cuda [--scenes gpu_work/scenes.txt] [--filter REGEX]
# Paths under --root become /content/pr/... in the scene files; every existing file a
# scene names comes along. Prints the size; scenes.txt in the archive has the new paths.
import subprocess, argparse, io, os, re, sys, tarfile
ap = argparse.ArgumentParser()
ap.add_argument('out')
ap.add_argument('--bin')
ap.add_argument('--root', default=os.path.expanduser('~/dev/pbrt_hydra'))
ap.add_argument('--scenes')
ap.add_argument('--filter')
a = ap.parse_args()
a.scenes = a.scenes or os.path.join(a.root, 'gpu_work/scenes.txt')
DST = '/content/pr'
here = os.path.dirname(os.path.abspath(__file__))
NAME = re.compile(r'"(/[^"\n]+|[^"\n]+\.[A-Za-z0-9]{2,6})"')
done, missing, total = set(), set(), 0

def place(path):  # path on the VM; None: outside the root
    p = os.path.abspath(path)
    return DST + p[len(a.root):] if p.startswith(a.root + '/') else None

def put(tar, name, data, mode=0o644):
    global total
    i = tarfile.TarInfo(name.lstrip('/'))
    i.size, i.mode = len(data), mode
    tar.addfile(i, io.BytesIO(data))
    total += len(data)

def add(tar, path):
    dst = place(path)
    if dst is None:
        missing.add(path + ' (outside --root)')
        return
    if dst in done:
        return
    done.add(dst)
    data = open(path, 'rb').read()
    if path.endswith('.pbrt'):
        text = data.decode('utf-8', 'surrogateescape')
        for m in set(NAME.findall(text)):
            q = os.path.join(os.path.dirname(path), m)
            if os.path.isfile(q):
                add(tar, q)
            elif os.path.isabs(m) and os.path.splitext(m)[1] and not m.endswith(('.pfm', '.exr')):
                missing.add(m)
        data = text.replace(a.root + '/', DST + '/').encode('utf-8', 'surrogateescape')
    put(tar, dst, data)

lines = []
with tarfile.open(a.out, 'w:gz', compresslevel=3) as tar:
    if a.bin:
        put(tar, DST + '/bin/punkray-cuda', open(a.bin, 'rb').read(), 0o755)
    # its libraries that aren't the system's (vast.sh puts them on the library path)
    for l in subprocess.run(['ldd', a.bin], capture_output=True, text=True).stdout.splitlines():
        w = l.split()
        if len(w) > 2 and w[1] == '=>' and w[2].startswith('/') and not re.match(r'/(usr/)?lib', w[2]):
            put(tar, DST + '/lib/' + w[0], open(w[2], 'rb').read(), 0o755)
            if w[0].startswith('libOpenImageDenoise.so'):  # what it loads while running: ldd doesn't list it
                d = os.path.dirname(w[2])
                for f in sorted(os.listdir(d)):
                    if re.match(r'libOpenImageDenoise_device_(cpu|cuda)\.so|libtbb\.so\.12$', f):
                        put(tar, DST + '/lib/' + f, open(os.path.join(d, f), 'rb').read(), 0o755)
    for f in ('render.py', 'probe.sh'):
        put(tar, DST + '/' + f, open(os.path.join(here, f), 'rb').read(), 0o755)
    for line in open(a.scenes):
        p = line.split()
        if len(p) < 2 or p[0][0] == '#' or (a.filter and not re.search(a.filter, p[0])):
            continue
        add(tar, p[1])
        lines.append(' '.join([p[0], place(p[1])] + p[2:]))
    put(tar, DST + '/scenes.txt', ('\n'.join(lines) + '\n').encode())
print('%d scenes, %d files, %.0f MB, packed %.0f MB' %
      (len(lines), len(done), total / 1e6, os.path.getsize(a.out) / 1e6))
for m in sorted(missing):
    print('missing:', m, file=sys.stderr)
