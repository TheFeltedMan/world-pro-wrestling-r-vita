#!/usr/bin/env python3
"""wpr_extract.py - makes the files the Vita port needs from your own disc image of Fire Pro Wrestling Returns (USA).

    python wpr_extract.py "path/to/Fire Pro Wrestling Returns (USA).iso"

Writes a folder called "wpr" (about 900 MB): the game's program, its data file, and its movies converted once to H.264
for the Vita's video hardware. Copy it to ux0:data/wpr/. The disc image itself is never changed.
Needs Python 3.8+ and ffmpeg with libx264 (on the PATH, or given with --ffmpeg).
"""
import argparse, hashlib, os, struct, subprocess, sys

FILES = {  # the two files of the disc that are used: size, SHA-1
    'SLUS_217.02': (2449840, '7c3ea319a73dcf2776c780f726cbd52d283869eb'),
    'FPR.ROM': (806027264, 'a96410910d2051b5fed17fba1334b0156bf0226c'),
}
# the movies inside FPR.ROM: sector as the game asks for it, length in sectors
MOVIES = [(0x314bc, 8073), (0x33445, 7441), (0x35156, 7777), (0x36fb7, 7033), (0x38b3c, 8065), (0x3aabd, 7473), (0x3c7ee, 7777), (0x3e64f, 6985), (0x438de, 51729), (0x502ef, 12129)]
WITH_SOUND = (0x438de, 0x502ef)
# the two looping menu backgrounds; the port recognises them by their size
LOOPS = ['ozawa/m2v/bg.m2v', 'ozawa/m2v/vsbg.m2v']
X264 = '-an -fps_mode passthrough -pix_fmt yuv420p -c:v libx264 -preset slow -crf 18 -maxrate 6M -bufsize 6M -profile:v high -level 3.1 -bf 0 -refs 2 -g 60 -x264-params aud=1:sliced-threads=0 -threads 4 -f h264'.split()


def iso_files(f):
    """name -> (sector, size) of the files in the disc's main folder"""
    f.seek(16 * 2048)
    pvd = f.read(2048)
    if pvd[1:6] != b'CD001':
        sys.exit('This is not a plain ISO image (2048 bytes per sector).')
    sector, size = struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0]
    f.seek(sector * 2048)
    d, o, out = f.read(size), 0, {}
    while o < size:
        n = d[o]
        if n == 0:
            o = (o // 2048 + 1) * 2048
            continue
        name = d[o + 33:o + 33 + d[o + 32]].split(b';')[0].decode('latin1')
        out[name] = (struct.unpack_from('<I', d, o + 2)[0], struct.unpack_from('<I', d, o + 10)[0])
        o += n
    return out


def copy(f, sector, size, path, want):
    h, left = hashlib.sha1(), size
    f.seek(sector * 2048)
    with open(path + '.part', 'wb') as g:
        while left:
            b = f.read(min(left, 1 << 22))
            if not b:
                sys.exit('The disc image ends too early.')
            g.write(b)
            h.update(b)
            left -= len(b)
    if h.hexdigest() != want:
        os.remove(path + '.part')
        sys.exit(f'{os.path.basename(path)} is not the one this port was made for (SHA-1 {h.hexdigest()}, expected {want}).\n'
                 'Only the unmodified USA version (SLUS-21702, v1.01) works.')
    os.replace(path + '.part', path)


def rom_index(f):
    """name -> (offset, size) of the files inside FPR.ROM; its table of contents is scrambled"""
    h = bytearray(f.read(2048))
    h += f.read(struct.unpack_from('<I', h, 8)[0] * 2048 - 2048)
    k = ~struct.unpack_from('<I', h, 12)[0] & 0xffffffff
    for o in range(0x80, len(h), 4):
        struct.pack_into('<I', h, o, struct.unpack_from('<I', h, o)[0] ^ k)
        k = ~((k << 5 & 0xffffffff) | (k >> 17)) & 0xffffffff
    out = {}

    def walk(block, prefix):
        o = block * 128
        for i in range(struct.unpack_from('<I', h, o)[0]):
            a, place, size = struct.unpack_from('<III', h, o + 4 + i * 12)
            q = o + (a & 0xffffff)
            name = h[q:h.index(0, q)].decode('latin1')
            if name in ('.', '..'):
                continue
            if a >> 31:
                walk(place, prefix + name + '/')
            else:
                out[prefix + name] = (place * 2048, size)
    walk(1, '')
    return out


def convert(ffmpeg, kind, data, path):
    p = subprocess.run([ffmpeg, '-hide_banner', '-loglevel', 'error', '-y', '-f', kind, '-i', 'pipe:0', *X264, path + '.part'], input=data)
    if p.returncode:
        sys.exit(f'ffmpeg could not convert {os.path.basename(path)}. It needs to be built with libx264.')
    os.replace(path + '.part', path)


def sound(b):
    """the movie's sound track (PS2 ADPCM, 48 kHz stereo), taken out of the stream unchanged"""
    p, e, o = 0, len(b), bytearray()
    while p < e - 6:
        if b[p:p + 3] != b'\0\0\1':
            p += 1
            continue
        k = b[p + 3]
        if k == 0xba:
            p += 14 + (b[p + 13] & 7)
            continue
        if k == 0xb9:
            break
        n = b[p + 4] << 8 | b[p + 5]
        if k == 0xbd:
            o += b[p + 9 + b[p + 8] + 4:p + 6 + n]
        p += 6 + n
    if o[:4] != b'SShd' or o[32:36] != b'SSbd' or struct.unpack_from('<4I', o, 8) != (16, 48000, 2, 1024):
        sys.exit('Unexpected sound track in a movie.')
    return bytes(o[40:40 + struct.unpack_from('<I', o, 36)[0]])


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('iso')
    a.add_argument('--out', default='wpr', help='folder to write (default: wpr)')
    a.add_argument('--ffmpeg', default='ffmpeg')
    a = a.parse_args()
    try:
        enc = subprocess.run([a.ffmpeg, '-hide_banner', '-encoders'], capture_output=True, text=True).stdout
    except OSError:
        sys.exit('ffmpeg was not found. Install it, or give its place with --ffmpeg.')
    if 'libx264' not in enc:
        sys.exit('This ffmpeg cannot make H.264 (no libx264).')
    os.makedirs(os.path.join(a.out, 'movies'), exist_ok=True)
    with open(a.iso, 'rb') as f:
        d = iso_files(f)
        for n, (size, sha) in FILES.items():
            if n not in d or d[n][1] != size:
                sys.exit(f'{n} is missing or has another size: this is not Fire Pro Wrestling Returns (USA, SLUS-21702, v1.01).')
            print('copying and checking', n, flush=True)
            copy(f, d[n][0], size, os.path.join(a.out, n), sha)
    with open(os.path.join(a.out, 'FPR.ROM'), 'rb') as f:
        index = rom_index(f)
        for sector, n in MOVIES:
            to = os.path.join(a.out, 'movies', '%x' % sector)
            f.seek((sector - 0x1000) * 2048)
            b = f.read(n * 2048)
            if sector in WITH_SOUND:
                with open(to + '.adp', 'wb') as g:
                    g.write(sound(b))
            if not os.path.exists(to + '.264'):
                print('converting movie %x' % sector, flush=True)
                convert(a.ffmpeg, 'mpeg', b, to + '.264')
        for name in LOOPS:
            place, size = index[name]
            to = os.path.join(a.out, 'movies', '%x.264' % (0x80000000 | size))
            if not os.path.exists(to):
                print('converting', name, flush=True)
                f.seek(place)
                convert(a.ffmpeg, 'mpegvideo', f.read(size), to)
    print('Done. Copy the folder to your Vita as ux0:data/wpr/')


if __name__ == '__main__':
    main()
