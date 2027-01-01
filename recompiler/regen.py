#!/usr/bin/env python3
"""regen.py GAMEFOLDER - makes src/gen/ from your own copy of the game (GAMEFOLDER holds SLUS_217.02, see extractor/).

lean.py translates the game's MIPS program to C++; this script then binds every call in it to the translated function,
to a hand-written one (src/native.cpp, rt.cpp, save.cpp) or to a trap. Never commit the result: it is made from the game."""
import glob, hashlib, os, re, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(os.path.dirname(HERE), 'src')
GEN = os.path.join(SRC, 'gen')


def put(path, text):  # leave the file alone if nothing changed, so that nothing is compiled again
    if not os.path.exists(path) or open(path).read() != text:
        open(path, 'w').write(text)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    elf = os.path.join(sys.argv[1], 'SLUS_217.02')
    if hashlib.sha1(open(elf, 'rb').read()).hexdigest() != '7c3ea319a73dcf2776c780f726cbd52d283869eb':
        sys.exit('SLUS_217.02 is not the one this port was made for.')
    if not os.path.exists(os.path.join(GEN, 'lean_table.inc')):
        subprocess.run([sys.executable, os.path.join(HERE, 'lean.py'), elf, GEN], check=True)
    made, called, native = set(), set(), set()
    for f in glob.glob(os.path.join(GEN, 'lean_*.cpp')):
        t = open(f).read()
        made |= set(re.findall(r'LEAN\((\w+)\)', t))
        called |= {x[2:] for x in re.findall(r'(?:CALL|TAIL)\((0x\w+)', t)}
    for f in ('native.cpp', 'rt.cpp', 'save.cpp'):
        native |= set(re.findall(r'(?:^|[};] ?)LEAN\((\w+)\)', open(os.path.join(SRC, f)).read(), re.M))
    o = ''
    for x in sorted(made | called | native):
        if x in native:
            o += 'extern "C" void native_%s(LP);template<> inline void leanDirect<0x%su>(LP){native_%s(ram,ctx);}\n' % (x, x, x)
        elif x in made:
            o += 'LEAN(%s);template<> inline void leanDirect<0x%su>(LP){lean_%s(ram,ctx);}\n' % (x, x, x)
        else:
            o += 'template<> inline void leanDirect<0x%su>(LP){leanMissing(0x%su);}\n' % (x, x)
    put(os.path.join(GEN, 'direct.inc'), o)
    put(os.path.join(GEN, 'native_table.inc'), ''.join('N(%s)\n' % x for x in sorted(native)))
    print(len(made), 'functions translated,', len(native), 'hand-written,', len(called - made - native), 'never called')


if __name__ == '__main__':
    main()
