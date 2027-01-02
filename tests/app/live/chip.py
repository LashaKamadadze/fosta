"""486: the security chip that seals the password file is still at it when the program is ended: what is new must be there at the next start.
At the end Fosta waits for it, for 8 s at most. The chip gives no answer as long as a file is there, and the file goes when the end has begun:
so it never depends on how fast the machine is.   RUN=chip.py tests/app/withdraw.sh"""
import os, subprocess, sys, threading
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kit
from kit import *
SLOW_CHIP = r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int go(const char *name, const char *p, int f, mode_t m) {
    if (p && strstr(p, "/dev/tpmrm") && !(f & O_PATH)) for (int i = 0; i < 6000 && !access(getenv("CHIP_WAITS"), F_OK); i++) usleep(10000);
    return ((int (*)(const char *, int, ...))dlsym(RTLD_NEXT, name))(p, f, m);
}
int open(const char *p, int f, ...) { va_list a; va_start(a, f); mode_t m = va_arg(a, mode_t); va_end(a); return go("open", p, f, m); }
int open64(const char *p, int f, ...) { va_list a; va_start(a, f); mode_t m = va_arg(a, mode_t); va_end(a); return go("open64", p, f, m); }
"""
so, waits = DIR + "/chip.so", DIR + "/chip-waits"
with open(DIR + "/chip.c", "w") as f: f.write(SLOW_CHIP)
subprocess.run(["gcc", "-shared", "-fPIC", "-O1", "-o", so, DIR + "/chip.c", "-ldl"], check=True)
def one(after): # the chip answers so many seconds after the end has begun; None: at once, as always
    name = f"chip{after}"; os.environ["WRAP"] = f"env LD_PRELOAD={so} CHIP_WAITS={waits}"
    if after is not None: open(waits, "w").close()
    try: a = App(name)
    finally: del os.environ["WRAP"]
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana")
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 500")
    if after is not None: check(not os.path.exists(a.home + "/data/fosta/secrets/store"), "nothing is saved yet: the chip has not answered"); threading.Timer(after, os.unlink, (waits,)).start()
    t = time.time(); a.quit(); t = time.time() - t
    if after is not None: check(t > after - .2, "the end has waited for it", t)
    a = App(name); ok = until(lambda: (m := a.model("none")["accounts"]) and m[0]["state"] == 0, 12)
    note(f"the chip answers {after} s after the end began: ended after {t:.1f} s; at the next start: {[(x['state'], x.get('error')) for x in a.model('none')['accounts']]}")
    check(ok, "signed in at the next start"); a.quit()
@test("486")
def ended_while_the_chip_works():
    if not os.path.exists("/dev/tpmrm0"): passed_over("this machine has no chip, or it is hidden: nothing to be seen here"); return
    one(None); one(2.5)
if __name__ == "__main__": sys.exit(kit.run(sys.argv[1:]))
