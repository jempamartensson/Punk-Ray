# Checks of run.sh: motion keys per object in the exported scenes.
import re, sys
import numpy as np
import OpenImageIO as oiio
fail = 0


def check(ok, what):
    global fail
    print(('PASS  ' if ok else 'FAIL  ') + what)
    fail |= not ok


def keys(name):
    """(red transform keys, flag poses, moving cubes, shutter open, camera keys)"""
    try:
        t = open(name + '.pbrt').read()
    except OSError:
        return None
    def part(p):
        m = re.search(r'^# /World/%s\n(.*?)(?=^# |\Z)' % p, t, re.S | re.M)
        return m.group(1) if m else ''
    def moves(s):
        m = re.search(r'punkraymotiontimes" \[([^\]]*)\]', s)
        return len(m.group(1).split()) if m else 2 if 'ActiveTransform StartTime' in s else 1
    flag = part('flag')
    m = re.search(r'"float motiontimes" \[([^\]]*)\]', flag)
    cubes = [l for l in t.split('\n') if 'punkrayinstanceid" ' in l and 'cubes' in l]
    cam = t.split('WorldBegin')[0]
    return (moves(part('red')), len(m.group(1).split()) if m else 1,
            sum(moves(l) > 1 for l in cubes), 'shutterclose' in cam, moves(cam))


def image(name):
    b = oiio.ImageBuf(name + '.exr')
    if b.has_error or not b.spec().width:
        check(False, '%s: no image (%s)' % (name, b.geterror()))
        sys.exit(1)
    return b.get_pixels(oiio.FLOAT)


def expect(name, what, *want):
    k = keys(name)
    check(k is not None and k[:4] == want, '%s: %s %s' % (name, what, k))


expect('plain', 'everything moves', 2, 2, 3, True)
expect('global_off', 'nothing moves', 1, 1, 0, False)
expect('red_off', 'only the ball stands still', 1, 2, 3, True)
expect('red_off_karma', "the same by Karma's setting", 1, 2, 3, True)
expect('red_on_karma', 'blur off, only the ball moves', 2, 1, 0, True)
expect('pbrt_wins', "pbrt's setting wins over Karma's", 2, 2, 3, True)
expect('flag_off', 'only the deforming mesh stands still', 2, 1, 3, True)
expect('flag_on', 'blur off, only the mesh deforms', 1, 2, 0, True)
expect('disabled', 'disableMotionBlur wins over the object', 1, 1, 0, False)
expect('samples', 'own sample counts', 5, 4, 3, True)
expect('samples_one', 'one sample: no blur', 1, 1, 3, True)
expect('cubes_off', 'instances stand still', 2, 2, 0, True)
expect('inherited', 'set on the parent: nothing moves', 1, 1, 0, True)
on, off = keys('cam'), keys('cam_off')
check(on is not None and on[4] == 2 and off[4] == 1, 'camera motion follows the render setting %s %s' % (on, off))
a, b, c = image('plain'), image('red_off'), image('inherited')
check(not np.array_equal(a, b), 'the image changes')
g = image('global_off')
check(abs(c[..., :3].mean() / g[..., :3].mean() - 1) < 0.02, 'same brightness with all objects off as with blur off')
for n in ('red_off', 'red_on_karma', 'inherited'):
    log = open(n + '.log').read()
    check(not re.search(r'warn|error|failed', log, re.I), n + ': no warnings')
sys.exit(fail)
