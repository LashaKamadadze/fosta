"""Every unit test and script many times, at rest and while the machine is busy; those that are sometimes
red are listed with what they said. By run.sh flaky [times] [name ...]. The table: build/gate/flaky.tsv"""
import collections, glob, os, re, subprocess, sys, time

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import gate


def main(args):
    times = int(args[0]) if args and args[0].isdigit() else 20
    only = [a for a in args if not a.isdigit()]
    gate.LOG = f"{gate.G}/flaky-log"
    B = f"{gate.T}/build/gcc/obj"
    if not os.path.exists(gate.program()):
        sys.exit("nothing is built: tests/gate/run.sh build unit first")
    gate.cameras("gcc", "app")
    jobs = [(f"unit:{os.path.basename(f)}", [f], gate.T, 300, {}) for f in sorted(glob.glob(f"{B}/tests/*")) if os.access(f, os.X_OK) and not f.endswith(".d")]
    apps, more = gate.app_jobs("gcc", f"{gate.LOG}/shots")
    jobs += [(f"app:{n}", cmd, at, limit, more | {"SHOTS": shots}) for n, cmd, at, limit, shots in apps]
    if only and not any(name in only or name.split(":")[1] in only for name, *_ in jobs):
        sys.exit("no test or script is called " + " ".join(only))
    out = open(f"{gate.G}/flaky.tsv", "a")
    out.write(f"# {time.strftime('%d %b %H:%M')}, {times} times each\n")
    for busy in (False, True):
        load = [subprocess.Popen(["sh", "-c", "while :; do :; done"], start_new_session=True) for _ in range(12 if busy else 0)]
        try:
            for name, cmd, at, limit, env in jobs:
                if only and name not in only and name.split(":")[1] not in only:
                    continue
                said, t0 = collections.Counter(), time.time()
                n = times if not busy else max(times // 2, 1)

                def once(i, name=name, cmd=cmd, at=at, limit=limit, env=env):
                    log = f"{gate.LOG}/{re.sub(r'[:/]', '-', name)}-{i}.log"
                    # each with a place of its own: two of the same script must not write over each other's pictures
                    mine = {"SHOTS": f"{env['SHOTS']}/{i}"} if env else {}
                    if mine:
                        os.makedirs(mine["SHOTS"], exist_ok=True)
                    code, _ = gate.run(cmd, log, limit, cwd=mine["SHOTS"] if at.startswith(gate.LOG) else at, env=env | mine)
                    if not code and not gate.rests(gate.text(log)):
                        code = 1
                    if code:
                        said[f"{gate.reason(log)}" if code > 0 else f"signal {-code}: {gate.reason(log)}"] += 1

                gate.pool([(once, i) for i in range(n)], 4 if busy else 2)
                bad = sum(said.values())
                state = "steady" if not bad else "RED" if bad == n else "FLAKY"
                print(f"{state:7} {name:28} {'busy' if busy else 'rest'}  {bad}/{n}  {(time.time() - t0) / n:5.1f} s each  {said.most_common(1)[0][0][:150] if bad else ''}", flush=True)
                out.write(f"{state}\t{name}\t{'busy' if busy else 'rest'}\t{bad}/{n}\t{'; '.join(f'{k} ({v}x)' for k, v in said.most_common(3))}\n")
                out.flush()
        finally:
            for p in load:
                p.kill()
                p.wait()


if __name__ == "__main__":
    main(sys.argv[1:])
