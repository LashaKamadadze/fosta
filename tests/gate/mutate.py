"""Do the tests notice? Breaks the program on purpose, one place at a time (mutations.txt), in a copy of its
own (build/gate/mutants), and sees whether any test turns red.
    build/gate/tools/python/bin/python3 -B tests/gate/mutate.py [word of the line ...]     (by run.sh mutants)
What survives is a behaviour that nobody guards. The table: build/gate/mutants.tsv"""
import glob, os, re, subprocess, sys, time

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import gate

M = f"{gate.G}/mutants"
B = "build/gcc"


def lines():
    out = []
    for s in open(f"{gate.HERE}/mutations.txt"):
        s = s.rstrip("\n")
        if s and not s.startswith("#"):
            p = [x.replace("\\|", "|").replace("\\n", "\n") for x in re.split(r"(?<!\\) \| ?", s, maxsplit=4)]
            out.append(p + [""] * (5 - len(p)))
    return out


def sh(cmd, log, limit, cwd=M, env=None):
    return gate.run(cmd, log, limit, cwd=cwd, env=env)[0]


def tests_for(file):
    """The unit tests that compile this file, the small ones first"""
    unit = []
    for t in glob.glob(f"{M}/tests/test_*.c"):
        uses = open(t).readline().replace("// uses:", "").split()
        have = [f for u in uses for f in glob.glob(f"{M}/src/{u}")]
        if f"{M}/src/{file}" in have:
            unit.append((len(have), os.path.basename(t)[5:-2]))
    return [n for _, n in sorted(unit)]


def main(words):
    gate.LOG = f"{gate.G}/mutants-log"
    os.makedirs(gate.LOG, exist_ok=True)
    os.makedirs(M, exist_ok=True)
    subprocess.run(["rsync", "-rlpc", "--delete", "--exclude=__pycache__", "--exclude=/build", "./", M + "/"], cwd=gate.T, check=True)
    if not os.path.exists(f"{M}/{B}"):
        subprocess.run(["cp", "-r", "--preserve=timestamps", f"{gate.T}/{B}", f"{M}/build/"]) if os.path.isdir(f"{M}/build") else (os.makedirs(f"{M}/build"), subprocess.run(["cp", "-r", "--preserve=timestamps", f"{gate.T}/{B}", f"{M}/build/"]))
    make = f"make -s -k -j{gate.JOBS} "
    log = f"{gate.LOG}/make.log"
    sound = {}  # a test that is red without us says nothing

    gate.T = M  # what follows is said about this copy
    apps, more = gate.app_jobs("gcc", f"{gate.LOG}/shots")
    # Without those that need the program linked in another way, and without the few that take minutes
    apps = {f"app:{n}": (cmd, at, limit, more | {"SHOTS": shots}) for n, cmd, at, limit, shots in apps if not n.startswith(("feel/", "crash/")) and n not in ("rest", "calendar_clock")}

    def passes(name):
        if name in apps:
            cmd, at, limit, env = apps[name]
            return sh(cmd, f"{gate.LOG}/{re.sub(r'[:/]', '-', name)}.log", limit, at, env) == 0
        if sh(f"{make} B={B} T={name} {B}/obj/tests/{name}", log, 600):
            return False
        return sh([f"{B}/obj/tests/{name}"], f"{gate.LOG}/{name}.log", 200) == 0

    def good(name):
        if name not in sound:
            sound[name] = passes(name)
        return sound[name]

    def scripts():
        """The first script that notices, four side by side"""
        found = []

        def one(name):
            if not found and sound[name] and not passes(name) and not passes(name):  # twice: a slow moment is no discovery
                found.append(name)

        gate.pool([(one, name) for name in apps], 4)
        return found[0] if found else None

    out = open(f"{gate.G}/mutants.tsv", "a")
    out.write(f"# {time.strftime('%d %b %H:%M')}\n")
    for owner, lost, file, old, new in lines():
        if words and not any(w in f"{owner} {lost} {file}" for w in words):
            continue
        path = f"{M}/src/{file}"
        was = open(path).read() if os.path.exists(path) else ""
        if was.count(old) != 1:
            print(f"stale     {file}: {lost} (the text is there {was.count(old)} times)", flush=True)
            out.write(f"stale\t{owner}\t{file}\t{lost}\t\n")
            continue
        unit = tests_for(file)
        for n in unit:
            good(n)
        t0, by = time.time(), None
        try:
            open(path, "w").write(was.replace(old, new))
            if sh(f"{make} CC='gcc -w' B={B}/obj {B}/obj/{file[:-2]}.o", log, 300):
                by = "the compiler (write it differently)"
            for n in unit:
                if not by and sound[n] and not passes(n):
                    by = f"unit:{n}"
            if not by:
                if any(a not in sound for a in apps):  # minutes, so only when the first one gets this far: the scripts with the program as it is
                    open(path, "w").write(was)
                    sh(f"{make} B={B}/obj {B}/obj/fosta", log, 900)
                    gate.pool([(good, a) for a in apps], 4)
                    open(path, "w").write(was.replace(old, new))
                sh(f"{make} CC='gcc -w' B={B}/obj {B}/obj/fosta", log, 900)
                by = scripts()
        finally:
            open(path, "w").write(was)
        print(f"{'noticed ' if by else 'SURVIVED'}  {file}: {lost}  [{by or owner}]  {time.time() - t0:.0f} s", flush=True)
        out.write(f"{'noticed' if by else 'SURVIVED'}\t{owner}\t{file}\t{lost}\t{by or ''}\n")
        out.flush()
    print("red without us, so not asked:", " ".join(n for n, ok in sound.items() if not ok) or "none")


if __name__ == "__main__":
    main(sys.argv[1:])
