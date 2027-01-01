#!/usr/bin/env python3
"""check_repo.py - run before every push: makes sure no game data or generated code is about to go to GitHub.

Looks at every file git would publish (tracked or staged) and stops if it finds the generated code (src/gen), a disc image,
game file, movie, picture or build by name, translated functions inside another file, a binary file, or a file over 1 MB.
Usage (in the repository folder, after `git add`):  python tools/check_repo.py
"""
import os, re, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NAME = re.compile(r'(^src/gen/)|(\.(bin|cue|iso|chd|vpk|rom|264|adp|mpg|m2v|png|xml|gxp)$)|((^|/)(SLUS|FPR|BASLUS))', re.I)


def main():
    files = [f for f in subprocess.run(['git', 'ls-files', '--cached'], cwd=ROOT, capture_output=True, text=True, check=True).stdout.split('\n') if f]
    bad = []
    for f in files:
        b = open(os.path.join(ROOT, f), 'rb').read()
        if NAME.search(f): bad.append(f'{f}: generated code, a game file, a picture or a build')
        if len(b) > 1 << 20: bad.append(f'{f}: bigger than 1 MB')
        if b'\0' in b: bad.append(f'{f}: a binary file')
        if len(re.findall(rb'^L_[0-9a-f]{6}:;', b, re.M)) > 3: bad.append(f'{f}: holds code translated from the game')
    print(f'{len(files)} files checked.')
    if bad:
        print('DO NOT PUSH:\n  ' + '\n  '.join(bad))
        sys.exit(1)
    print('OK: no game data or generated code found.')


if __name__ == '__main__':
    main()
