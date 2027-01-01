#!/usr/bin/env python3
"""Our OpenPGP code in the interoperability test suite of tests.openpgp.org, side by side with Sequoia, rPGP and GnuPG: each reads what each has written,
and all read what the suite itself has made, right and wrong.
  python3 -I tests/pgp/interop-suite.py DIR [regular expression for the titles of tests]    DIR: new or its own from before; from the top of the sources, in the dev shell
Not in the gate: the suite (GPL, never part of the program) and its Rust crates come from the network, and it takes half an hour to build and as long to run.
It is built and run in a sandbox that sees DIR and /nix, the run without a network. Ours is tests/pgp/sop.c. What it asks for that the program does not
do at all, sop.c refuses as unsupported: those are counted. Every other failure of ours has to stand in DIFFERS, with the reason why it is right."""
import base64, collections, glob, json, os, re, subprocess, sys

COMMIT, SUM = "7bbe298f3a8e5d300a80eccbea6a7dc107ba5a2c", "sha256-s4My04vKMP+iJhMPrlXDAs7xZJNY3o+8Ck8v9w6FnoA="
TESTS = 426  # in all; a run that ended before its end does not pass
# How often each has read what each has made, in a whole run; "" is the suite itself, "made" all that it was asked for. A run in which somebody read nothing does not pass
WHO = ("Fosta", "sqop", "rsop", "GnuPG")
VECTORS = {"Fosta": (300, 54, 54, 54, 54), "sqop": (300, 146, 146, 146, 146), "rsop": (300, 179, 179, 179, 179), "GnuPG": (300, 41, 41, 41, 41), "": (1957, 1759, 1753, 1759, 1493)}  # made, and read by each of WHO
NEW = "a kind of key that we do not have: "
OLD_GPG = "GnuPG has nothing of version 6 and no SEIPDv2, by choice; "
# Each row: who has a trouble with it, what he says himself, the test, its case or maker, why that is right. Regular expressions, whole but for the second.
# Nothing is taken for explained that no row names; and where a stranger has the trouble with something of ours, he must have it with somebody else's, too
DIFFERS = [
    # What the program does not do at all; tests/pgp/sop.c says so
    ("Fosta", r"unsupported command: inline-sign", r".*", r".*", "letters are signed apart (RFC 3156) or inside the encryption; signed messages and cleartext are only read"),
    ("Fosta", r"does not encrypt to a password|one signs|one user ID for a key|the program wants", r".*", r".*", "the program encrypts to keys, one key signs, and a new key has one name and address"),
    ("Fosta", r"unsupported option: --(verify-)?with-key$", r".*", r".*", "keys agreed on beforehand: a draft of the suite's, in no standard"),
    # Kinds of keys that are not there: refused, never misread
    ("Fosta", r"This is a kind of key that is not supported", r".*(ML-DSA|Curve448|Ed448|PQC).*|Key Generation.*", r"(?!.*(rfc4880|performance)).*", NEW + "Curve448, or the ones of RFC 9980 after quantum computers"),
    ("Fosta", r"damaged or of a kind that is not supported", r".*Curve448.*", r".*", NEW + "Curve448"),
    ("Fosta", r"cannot be used to encrypt|for a key you do not have|Your key for this letter cannot be used", r".*ML-KEM.*|.*PQC.*|Key Generation.*", r"Fosta|rsop|profile: (rfc9580|rfc9980-v4)|V[46] Ed25519/ML-KEM.*", NEW + "ML-KEM, RFC 9980"),
    # Where we read, and the suite would rather have us refuse. We say nothing, so what stands here is empty
    ("Fosta", r"\A\Z", r"RSA key sizes \((primary key|subkey), (signing|verification|encryption)\)", r"2k|2k \+ 1|3k - [12]", "RFC 9580, 12.4: SHOULD NOT below 3072 bits, MUST NOT below 2048. We hold to the second, and give no warning: decided so on 1 January 2027"),
    ("Fosta", r"\A\Z", r"RSA key sizes \((primary key|subkey), decryption\)", r"1k.*|2k.*|3k - [12]", "a letter that is there already is opened, whatever its key is worth; the standard asks for a warning, which we do not give"),
    ("Fosta", r"\A\Z", r"Non-encryption recipients", r"Encrypted to .*", "the same: what somebody has locked with a key of ours that is not meant for it is still a letter to us. No sentence of RFC 9580 forbids it, and nothing is told about a wrong padding"),
    ("Fosta", r"\A\Z", r"Detached signature with Subpackets", r"Future creation time", "the clocks of two people differ: up to a day ahead is let pass"),
    ("Fosta", r"\A\Z", r"Temporary validity", r"Cert A, sig t2-t3", "a name whose signature had run out for a month and was then renewed: only the newest is looked at, as RFC 9580, 5.2.3.10 says. GnuPG and rPGP do the same"),
    # What we make in another way than the suite expects
    ("Fosta", r"with type Binary, but Text|\AText signature", r".*", r".*", "the program signs as text, so that a mail server that changes the ends of lines does not break it"),
    ("Fosta", r"\AProducer did not use SHA(384|512), but SHA256", r"Sign.Encrypt-Decrypt.Verify roundtrip with key 'Bob', SHA(384|512)", r"Fosta", "we sign with SHA-256 (P-384 with SHA-384), which everybody has to know (9.5); the wishes in a key are not looked at"),
    # A lone CR, which is in no letter
    ("Fosta|sqop", r"does not match this letter|No acceptable signatures", r"Detached text-mode Sign-Verify roundtrip with (trailing )?bare CR character", r"sqop|Fosta", "is it the end of a line? 5.2.1.2 does not say. Sequoia thinks so; rPGP and GnuPG think as we do"),
    ("GnuPG", r"BAD signature", r"Detached text-mode Sign-Verify roundtrip with trailing (bare CR|null) character", r"Fosta", "GnuPG takes the last of these characters away; it says the same of rPGP's"),
    # GnuPG, and the wrapper that the suite has for it
    ("GnuPG", r'invalid option "--(verifications-out|with-key-password)"', r".*", r"Fosta", "the suite's wrapper of GnuPG knows no options: it cannot be asked for signatures inside a message, nor given a passphrase"),
    ("GnuPG", r"unknown version 6|Invalid keyring", r".*", r"Fosta", OLD_GPG + "the key or the message is of that kind because the key says that its owner can read it"),
    ("GnuPG", r"secret key info missing", r".*v4 (Curve25519 key|Ed25519/.*key)", r"Fosta", OLD_GPG + "nor the new kinds of Curve25519 keys"),
    ("sqop|rsop", r"because: Unsupported option", r".*", r"Fosta", "they do not have those keys agreed on beforehand either"),
]

def main():
    if len(sys.argv) < 2: sys.exit(__doc__)
    if not os.path.exists("tests/pgp/sop.c"): sys.exit("from the top of the sources")
    d = os.path.abspath(sys.argv[1]); src, suite = d + "/src", d + "/target/release/openpgp-interoperability-test-suite"
    os.makedirs(d, exist_ok=True)
    nix = lambda *what: subprocess.run(["nix", "build", "--no-link", "--print-out-paths", *("nixpkgs#" + w for w in what)], check=True, capture_output=True, text=True).stdout.split()
    tools = nix("bash", "coreutils", "gnugrep", "gnused", "gawk", "git", "gnupg", "sequoia-sop", "rsop")
    path = ":".join(p + "/bin" for p in tools if os.path.isdir(p + "/bin"))
    tool = lambda name: next(p for p in (f"{q}/{name}" for q in path.split(":")) if os.path.exists(p))
    def boxed(more, env, *cmd, cwd=src, **kw):
        args = ["nice", "bwrap", "--unshare-all", *more, "--die-with-parent", "--ro-bind", "/nix", "/nix", "--ro-bind", "/bin", "/bin", "--ro-bind", "/usr", "/usr", "--dev", "/dev", "--proc", "/proc",
                "--tmpfs", "/tmp", "--bind", d, d, "--chdir", cwd, "--clearenv"]
        for k, v in {"HOME": d + "/home", "PATH": path, **env}.items(): args += ["--setenv", k, v]
        return subprocess.run([*args, *cmd], **kw)
    os.makedirs(d + "/home", exist_ok=True)
    if not os.path.exists(suite):
        fetch = f'(import (builtins.getFlake "nixpkgs") {{ }}).fetchFromGitLab {{ owner = "openpgp.org"; repo = "openpgp-interoperability-test-suite"; rev = "{COMMIT}"; hash = "{SUM}"; }}'
        got = subprocess.run(["nix", "build", "--impure", "--no-link", "--print-out-paths", "--expr", fetch], check=True, capture_output=True, text=True).stdout.split()[0]
        subprocess.run(["cp", "-r", "--no-preserve=mode,ownership", got, src], check=True); os.chmod(src + "/glue/gpg", 0o755)
        dev = nix("nettle_3.dev", "gmp.dev", "openssl.dev", "sqlite.dev", "bzip2.dev", "glibc.dev"); clang = nix("llvmPackages.libclang.lib")[0]
        build = nix("cargo", "rustc", "gcc", "pkg-config")
        boxed(["--share-net", "--ro-bind", "/etc/resolv.conf", "/etc/resolv.conf"],
              {"PATH": ":".join(b + "/bin" for b in build) + ":" + path, "CARGO_HOME": d + "/cargo", "CARGO_TARGET_DIR": d + "/target", "RUSTC_BOOTSTRAP": "1", "SSL_CERT_FILE": nix("cacert")[0] + "/etc/ssl/certs/ca-bundle.crt",
               "PKG_CONFIG_PATH": ":".join(p + "/lib/pkgconfig" for p in dev), "LIBCLANG_PATH": clang + "/lib",
               "BINDGEN_EXTRA_CLANG_ARGS": " ".join("-I" + p for p in [*(p + "/include" for p in dev), *glob.glob(clang + "/lib/clang/*/include")])},
              "bash", "-c", "git init -q . && git -c user.name=x -c user.email=x@x commit -q --allow-empty -m x; cargo build --release --locked -j" + os.environ.get("JOBS", "2"), check=True)
    sop = d + "/sop"
    subprocess.run(["gcc", "-std=gnu23", "-O2", "-g", "-Wall", "-Wextra", "-Wshadow", "-Wno-missing-field-initializers", "-Wno-format-truncation", "-Isrc", "-o", sop, "tests/pgp/sop.c",
                    *(f for k in ("pgp", "smime", "mime") for f in sorted(glob.glob(f"src/pim/{k}*.c")) if not f.endswith("/pgp.c")), "src/mail/parts.c", "src/mail/plain.c", "src/pim/charset.c", "src/draw/inflate.c",
                    "src/base/base.c", *sorted(glob.glob("src/crypto/*.c")), "-lm", "-lpthread"], check=True)
    drivers = [{"id": "Fosta", "path": sop}, {"id": "sqop", "path": tool("sqop")}, {"id": "rsop", "path": tool("rsop")}, {"id": "GnuPG", "path": src + "/glue/gpg", "env": {"GNUPG_BIN": tool("gpg")}}]
    json.dump({"drivers": drivers, "rlimits": {}}, open(d + "/config.json", "w"))
    out = d + "/results.json"
    if os.path.exists(out): os.remove(out)
    with open(d + "/run.log", "w") as log:
        ended = boxed([], {"RAYON_NUM_THREADS": os.environ.get("JOBS", "2")}, suite, "--config", d + "/config.json", "--sandbox", "false", "--json-out", out, *(["--retain-tests", sys.argv[2]] if sys.argv[2:] else []), stdout=log, stderr=subprocess.STDOUT)
    if ended.returncode or not os.path.exists(out): sys.exit(f"the suite did not come to its end ({ended.returncode}):\n" + open(d + "/run.log").read()[-3000:])
    sys.exit(judge(json.load(open(out)), len(sys.argv) > 2))
# In these the suite looks itself at what was made, and nobody reads it. Everywhere else somebody has to, unless the maker says why there is nothing to read
ONLY_MADE = r"(Cleartext Sign|Detached Sign|Inline Sign|Encrypt|Sign and Encrypt) (with|to) [^,]*|Key Generation( with Password)?, (?!.*roundtrip).*"
def judge(results, part):
    n, used, bad, tests, seen = collections.Counter(), set(), [], 0, collections.Counter()
    said = lambda v: any(c.isprintable() and not c.isspace() for c in v or "") # no kind of white space, nor what has no width, says anything
    def ran(x): # one and the same run shows its command and what it wrote. Of how it ended the suite keeps the score, and a word when it was not well: then that will do
        wrote = lambda v: said(base64.b64decode(v or "").decode("utf-8", "replace"))
        return any(isinstance(a, dict) and said(a.get("command")) and (any(wrote(a.get(o)) for o in ("stdout", "stderr")) or (x["score"] != "Success" and said(x.get("error")))) for a in x.get("artifacts") or [])
    def says(x): # the suite's word, and what the program itself wrote last
        runs = [a for a in x.get("artifacts") or [] if isinstance(a, dict)]
        return (x.get("error") or "").strip(), (base64.b64decode(runs[-1].get("stderr") or "").decode("utf-8", "replace").strip() if runs else "")
    for section in results["results"]:
        for t in section["results"]:
            tests += 1
            names = [c["id"] for c in t["consumers"]]
            if names[:1] != ["Fosta"] or len(names) != 4: bad.append(f"{t['title']}: read by {names}, and not by all four")
            for r in t["results"]:
                by = r["artifacts"].get("producer") or ""
                case = r["description"] or by
                whom = by if by in WHO else ""
                seen[whom, "made"] += 1
                if whom and not ran(r["artifacts"]): bad.append(f"{t['title']} | {case} | made by {whom}, and nothing shows that it ran")
                if not (any(b and b.get("score") for b in r["results"]) or said(r["artifacts"].get("error")) or re.fullmatch(ONLY_MADE, t["title"])): bad.append(f"{t['title']} | {case}: nobody has read it")
                for name, b in zip(names, r["results"]):
                    shown = bool(b and b.get("score") and ran(b)); seen[whom, name] += shown
                    if b and b.get("score") and not shown: bad.append(f"{t['title']} | {case} | {name}: {b['score']}, and nothing shows that it ran")
                made = [("Fosta", r["artifacts"])] if by == "Fosta" else []
                for name, x in made + [(a, b) for a, b in zip(names, r["results"]) if b and "Fosta" in (a, by)]:
                    how, whose = x["score"], "ours" if name == "Fosta" else "others with ours"
                    n[f"{whose}: {how}"] += 1
                    if how in ("Success", "Neutral"): continue # Neutral: the suite has no opinion
                    word, own = says(x)
                    def fits(row):
                        who, cause, title, form, _ = row
                        if not (re.fullmatch(who, name) and re.fullmatch(title, t["title"], re.S) and re.fullmatch(form, case, re.S)): return False
                        if not (word + own == "" if cause == r"\A\Z" else re.search(cause, word) or re.search(cause, own)): return False
                        if name == "Fosta" or how == "Unsupported": return True # Unsupported: he refused the options he was called with, and has not looked at ours
                        at = names.index(name) # does he say the same of something that is not ours, and that somebody else can read?
                        return any(q["artifacts"].get("producer") not in ("Fosta", name) and len(q["results"]) > at and (y := q["results"][at]) and y["score"] == how and any(re.search(cause, w) for w in says(y))
                                   and any(z and z["score"] == "Success" for k, z in enumerate(q["results"]) if k != at) for q in t["results"])
                    why = next((i for i, row in enumerate(DIFFERS) if fits(row)), None)
                    if why is None: bad.append(f"{t['title']} | {case} | made by {by or 'the suite'} | {name}: {how}\n    {word}\n    {own[-500:]}")
                    else: used.add(why); n[f"   {whose}, explained: " + DIFFERS[why][4]] += 1
    if not part:
        bad += [f"nothing differs like this any more: {DIFFERS[i][:4]}" for i in range(len(DIFFERS)) if i not in used]
        if tests != TESTS: bad.append(f"{tests} tests, not {TESTS}")
        for whom, want in VECTORS.items():
            for what, w in zip(("made", *WHO), want):
                if seen[whom, what] != w: bad.append(f"made by {whom or 'the suite'}, {what if what == 'made' else 'read by ' + what}: {seen[whom, what]}, not {w}")
    bad += [f"{w} has read nothing" for w in WHO if not any(seen[whom, w] for whom in VECTORS)] # also where only a part was asked for
    if not n["ours: Success"]: bad.append("nothing of ours was read or written")
    for k, v in sorted(n.items()): print(f"{v:6} {k}")
    for whom in VECTORS: print(f"   made by {whom or 'the suite':9} {seen[whom, 'made']:5}, read by " + ", ".join(f"{w} {seen[whom, w]}" for w in WHO))
    if part: print("a part of the suite: the numbers above are not compared")
    print(f"{tests} tests, {len(bad)} without a reason")
    for b in bad: print("FAILED", b)
    return bool(bad)
if __name__ == "__main__": main()
