#!/usr/bin/env python3
"""The processes in which letters are read end when nobody looks at those letters any more: a letter's own window was
closed, or Fosta was locked. tests/app/boxes_end.py [program]"""
import glob, os, subprocess, sys, tempfile, time

here = os.path.dirname(os.path.realpath(__file__))
program = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else here + '/../../build/fosta')
SCRIPT = '''size 1440 1200 1
wait 300
cmd settings
click "Privacy" tab
click "Set a passphrase"
type correct horse
key tab
type correct horse
key enter
expect "Lock now"
key esc
check settings closed
click "Giorgi, me, Bookshelf"
wait 900
dclick "Samuel Okafor, [loom"
wait 900
check windows 2
shot two.png
wait 500
window 1
key esc
wait 700
window 0
check windows 1
shot one.png
wait 500
cmd settings
click "Privacy" tab
click "Lock now"
expect "Unlock"
wait 700
shot locked.png
wait 500
type correct horse
key enter
absent "Unlock"
check open yes
wait 900
shot back.png
wait 500
quit
'''


def boxes(pid):
    found = set()
    for path in glob.glob(f'/proc/{pid}/task/*/children'):
        try:
            for k in open(path).read().split():
                if open(f'/proc/{k}/stat').read().rsplit(')', 1)[1].split()[0] != 'Z':
                    found.add(int(k))
        except OSError:
            pass
    return found


def main():
    with tempfile.TemporaryDirectory() as d:
        open(d + '/s.txt', 'w').write(SCRIPT)
        p = subprocess.Popen([program, '--demo', '--headless', 's.txt'], cwd=d)
        seen = {}
        while p.poll() is None:
            for name in ('two', 'one', 'locked', 'back'):
                if name not in seen and os.path.exists(f'{d}/{name}.png'):
                    time.sleep(.2)
                    seen[name] = boxes(p.pid)
            time.sleep(.02)
    bad = p.returncode != 0 or len(seen) != 4
    if not bad:
        two, one, locked, back = (seen[k] for k in ('two', 'one', 'locked', 'back'))
        print(f"two letters open {len(two)}, one closed {len(one)}, locked {len(locked)}, unlocked {len(back)}; ended {len(two - one)} and {len(one - locked)}")
        for ok, what in ((len(two - one) >= 1, "closing a letter's window ends its box"), (len(one - locked) >= 1, 'locking ends the box of the open letter')):
            if not ok:
                bad = True
                print('NOT', what)
    print('FAILED' if bad else 'ok     ', 'boxes_end')
    sys.exit(bad)


if __name__ == '__main__':
    main()
