#!/usr/bin/env python3
"""Our TLS client against BoringSSL's test runner ("BoGo"), a server that gets one thing wrong at a time: 8,108 tests, some minutes.
  python3 -I tests/net/bogo.py DIR [pattern of a test's name ...]     DIR: new or its own from before; from the top of the sources, in the dev shell
Not in the gate: it needs the network once, for BoringSSL, fixed by its sum, and the three Go modules of its runner (their sums stand in its go.sum).
What it does:
  - the runner is built with two small changes: it tells the shim the name of the test and which versions its server has, and lets
    the age of a ticket be up to two seconds more than it says, never less: its clock stands still while a test runs, and ours does not.
    That ours is right to the millisecond is shown by test_ticket_age in tests/test_tls.c;
  - tests/net/bogo.c, the shim, runs every test about a client of TLS 1.3. The others are about servers, DTLS, QUIC and TLS 1.2: DIR/skipped;
  - bogo-excused.txt names each test that we need not pass, with the reason and with what has to happen in it. One that passes has to go from there;
  - where we answer otherwise than BoringSSL, DIFFERS says how and why that is right. That too is checked: it must still be so."""
import collections, json, os, re, subprocess, sys

VERSION, SUM = "0.20261105.0", "sha256-/0V/4R4opWgHOA75IIEAXRFgzHu8QzmmuVrCj/WdJ/w="
TESTS, OURS = 8108, 1028  # in all, and of these about a client of TLS 1.3; a run that ended before its end does not pass

# What the runner calls an error, and what we call it (tls_fault, or the sentence for the person)
MAP = {
    ":PARSE_TLSEXT:": ["malformed protocol choice"],
    ":INVALID_ALPN_PROTOCOL:": ["protocol nobody offered"],
    ":BAD_DECRYPT:": ["was damaged or altered on the way"], ":DECRYPTION_FAILED_OR_BAD_RECORD_MAC:": ["was damaged or altered on the way", "record too short", "record without a type"],
    ":BAD_ECPOINT:": ["bad key share"], ":BAD_SIGNATURE:": ["could not prove that its certificate is its own"], ":UNSUPPORTED_ALGORITHM:": ["could not prove that its certificate is its own"],
    ":DATA_LENGTH_TOO_LONG:": ["record too long"], ":ENCRYPTED_LENGTH_TOO_LONG:": ["record too long"],
    ":DECODE_ERROR:": ["bad ServerHello", "version nobody offered", "certificate request with", "malformed", "no certificate", "retry without a change"], ":DIGEST_CHECK_FAILED:": ["was altered on the way"],
    ":DUPLICATE_EXTENSION:": ["repeated extension"], ":ERROR_PARSING_EXTENSION:": ["extension nobody asked for", "malformed"],
    ":HANDSHAKE_FAILURE_ON_CLIENT_HELLO:": ["refused the encryption offered"], ":INVALID_OUTER_RECORD_TYPE:": ["unencrypted record"],
    ":OLD_SESSION_PRF_HASH_MISMATCH:": ["ticket nobody offered"], ":PEER_DID_NOT_RETURN_A_CERTIFICATE:": ["no certificate"],
    ":TOO_MANY_EMPTY_FRAGMENTS:": ["too many empty records"], ":TOO_MANY_KEY_UPDATES:": ["too many key updates"],
    ":UNEXPECTED_EXTENSION:": ["extension nobody asked for", "misplaced extension"], ":UNEXPECTED_MESSAGE:": ["message out of order", "second retry"],
    ":EXCESS_HANDSHAKE_DATA:": ["handshake data across a change of keys"], ":MISSING_KEY_SHARE:": ["no key share"], ":EMPTY_HELLO_RETRY_REQUEST:": ["retry without a change"],
    ":SECOND_SERVERHELLO_VERSION_MISMATCH:": ["only offers an outdated kind of encryption", "version nobody offered"], ":PSK_IDENTITY_NOT_FOUND:": ["ticket nobody offered"],
    ":KEY_USAGE_BIT_INCORRECT:": ["does not allow its key to sign"],
    ":UNEXPECTED_RECORD:": ["data before the handshake", "unknown record inside", "data during the handshake"],
    ":UNSUPPORTED_PROTOCOL:": ["only offers an outdated kind of encryption", "version nobody offered"], ":WRONG_CIPHER_RETURNED:": ["cipher nobody offered", "cipher changed after a retry"],
    ":WRONG_CURVE:": ["key share nobody offered", "retry for a key it already has"], ":WRONG_SIGNATURE_TYPE:": ["signature type nobody offered", "could not prove that its certificate is its own"],
}
OFFER = "our offer is fixed, and has more than the test thinks: "
DIFFERS = {  # test: (what must stand in its report, why it is right)
    "UnencryptedEncryptedExtensions": ("fault: unencrypted record", "8446, 5: a record of a kind that does not belong there is unexpected_message; the runner wants the code of a broken seal"),
    "SendWarningAlerts-TLS13": ("ended the connection with an error", "8446, 6: every alert but close_notify and user_canceled is an error whatever its level says, and both sides just close; the runner wants an alert back"),
    "SendBogusAlertType": ("ended the connection with an error", "the same: the level means nothing in TLS 1.3"),
    "SendUserCanceledAlerts-TooMany-TLS13": ("unexpected success", "8446 sets no limit; BoringSSL ends at 5 in a row, we at 33"),
    "TLS13-HRR-InvalidCompressionMethod": ("fault: bad ServerHello", "4.1.3 names no alert; a field with a wrong value is illegal_parameter (6.2), the runner wants decode_error"),
    "CheckRecordVersion-TLS13": ("unexpected success", "5.1: legacy_record_version MUST be ignored for all purposes"),
    "DuplicateExtensionClient-TLS-TLS13": ("fault: extension nobody asked for", "4.2: an extension that nobody asked for is unsupported_extension; the first of the two is one already"),
    "EncryptedExtensionsWithKeyShare-TLS13": ("fault: misplaced extension", "4.2: one that is known and stands in the wrong message is illegal_parameter"),
    "TrailingMessageData-TLS13-ServerFinished-TLS": ("fault: malformed Finished", "6.2: a wrong length is decode_error; the runner wants decrypt_error"),
    "GarbageCertificate-Client-TLS13": ("The certificate is damaged", "6.2: bad_certificate is the alert for a corrupt one; the runner wants decode_error"),
    "RejectEmptyCertificateAuthorities-Client-TLS-TLS13": ("asks for a client certificate", "4.3.2: what is not known in a request for a certificate is ignored. We have none to choose, so nobody reads the list of authorities"),
    "ExtensionTrailingData-CertificateAuthorities-Client-TLS-TLS13": ("asks for a client certificate", "the same"),
    "TLS13-Client-NonminimalTicketFlags": ("unexpected success", "4.6.1: what is not known in a ticket is ignored; flags in tickets (RFC 9149) we do not have"),
    "TLS13-Client-EmptyTicketFlags": ("unexpected success", "the same"),
    "EMS-Forbidden-TLS13": ("unexpected success", "nothing wrong is sent: this server only answers an extension of TLS 1.2 that we do not offer"),
    "RenegotiationInfo-Forbidden-TLS13": ("unexpected success", "the same"),
    "Client-VerifyDefault-Ed25519-TLS13": ("unexpected success", OFFER + "Ed25519"),
    "Ed25519DefaultDisable-NoAccept": ("unexpected success", OFFER + "Ed25519"),
    "Ed25519DefaultDisable-NoAdvertise": ("unexpected success", OFFER + "Ed25519"),
    "VerifyPreferences-Enforced": ("unexpected success", OFFER + "every kind of signature that we know"),
    "VerifyPreferences-NoCommonAlgorithms": ("unexpected success", OFFER + "every kind of signature that we know"),
    "DisabledCurve-HelloRetryRequest-TLS13": ("unexpected success", OFFER + "P-384"),
    "UnsolicitedServerNameAck-TLS-TLS13": ("unexpected success", OFFER + "the name of the server, always. tests/test_tls.c has the case without one"),
    "SendUnsolicitedOCSPOnCertificate-TLS13": ("unexpected success", OFFER + "the question for a stapled answer"),
    "UnofferedExtension-Client-TLS13": ("fault: protocol nobody offered", OFFER + "ALPN; the protocol in the answer is refused"),
    **{f"Client-VerifyDefault-{k}-TLS13": ("too weak or of an unknown kind", "the certificate comes first, and its key is of a kind that we do not have: unsupported_certificate")
       for k in ("ECDSA_P521_SHA512", "ML-DSA-44", "ML-DSA-65", "ML-DSA-87")},
    **{f"Downgrade-{v}-Client-TLS": ("no cipher suite supported by both", "we offer no suite of TLS 1.2, so the server cannot even begin. tests/test_tls.c has the mark of a downgrade") for v in ("TLS1", "TLS11", "TLS12")},
    "PostQuantumEnabledByDefaultInClients": ("no curve supported by both", "X25519MLKEM768 is not offered: we do not have ML-KEM"),
}

def excuses():
    """bogo-excused.txt: the name of a test -> why it need not pass, and what has to happen in it"""
    out, why = {}, None
    for l in open("tests/net/bogo-excused.txt").read().splitlines():
        if l.startswith("  "):
            if l[2:] in out or l[2:] in DIFFERS: sys.exit(f"bogo-excused.txt: {l[2:]} stands there twice, or in DIFFERS too")
            out[l[2:]] = why
        elif l and l[0] != "#": why = tuple(l.split(" ~ "))
    return out

def main():
    if len(sys.argv) < 2: sys.exit(__doc__)
    top, d = os.getcwd(), os.path.abspath(sys.argv[1])
    if not os.path.exists("src/net/tls.c"): sys.exit("from the top of the sources")
    os.makedirs(d, exist_ok=True)
    build = lambda what: subprocess.run(["nix", "build", "--impure", "--no-link", "--print-out-paths", "--expr", f'(import (builtins.getFlake "nixpkgs") {{ }}).{what}'], check=True, capture_output=True, text=True).stdout.split()[0]
    suite, runner, shim = d + "/boringssl", d + "/runner", d + "/shim"
    home = {"HOME": d + "/home", "PATH": os.environ["PATH"], "TMPDIR": d}
    if not os.path.exists(runner):
        go = build("go") + "/bin/go"
        subprocess.run(["cp", "-r", "--no-preserve=mode,ownership", build(f'fetchgit {{ url = "https://boringssl.googlesource.com/boringssl"; rev = "refs/tags/{VERSION}"; hash = "{SUM}"; fetchSubmodules = true; name = "boringssl"; }}'), suite], check=True)
        def change(name, old, new):
            path = f"{suite}/ssl/test/runner/{name}"; t = open(path).read()
            if t.count(old) != 1: sys.exit(f"{name} is not the one these changes are for: {old}")
            open(path, "w").write(t.replace(old, new))
        change("runner.go", "\tvar env []string\n", "\tnewest := func(c *Config) string { return strconv.Itoa(int(c.maxVersion())) }\n\tagain := test.resumeConfig\n\tif again == nil {\n\t\tagain = &test.config\n\t}\n"
               '\tenv := append(os.Environ(), "BOGO_TEST="+test.name, "BOGO_NEWEST="+newest(&test.config), "BOGO_NEWEST_AGAIN="+newest(again))\n')
        change("handshake_server.go", "clientTicketAge != config.Bugs.ExpectTicketAge", "(clientTicketAge < config.Bugs.ExpectTicketAge || clientTicketAge > config.Bugs.ExpectTicketAge+2*time.Second)")
        subprocess.run([go, "test", "-c", "-o", runner, "."], cwd=f"{suite}/ssl/test/runner", check=True, env={**home, "GOFLAGS": "-mod=mod", "GOTOOLCHAIN": "local", "GOTELEMETRY": "off", "CGO_ENABLED": "0"})
    from glob import glob
    subprocess.run(["gcc", "-std=gnu23", "-O1", "-g", "-Wall", "-Wextra", "-Wshadow", "-Wno-missing-field-initializers", "-Wno-format-truncation", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-Isrc", "-o", shim, "tests/net/bogo.c", "src/base/base.c", *sorted(glob("src/crypto/*.c")), "-lm", "-lpthread"], check=True)
    json.dump({"DisabledTests": {}, "ErrorMap": MAP}, open(d + "/config.json", "w"))
    open(d + "/skipped", "w").close()
    only = ["-test", ";".join(sys.argv[2:])] if sys.argv[2:] else []
    if os.path.exists(d + "/results.json"): os.remove(d + "/results.json")
    with open(d + "/out", "w") as out:
        ended = subprocess.run([runner, "-json-output", d + "/results.json", "-test.timeout", "5h", "-shim-path", shim, "-shim-config", d + "/config.json", "-pipe", "-allow-unimplemented", "-num-workers", os.environ.get("JOBS", "2"), *only],
                       cwd=f"{suite}/ssl/test/runner", stdout=out, stderr=subprocess.STDOUT, env={**home, "BOGO_SKIPPED": d + "/skipped"})
    # ── Judging ─
    text = open(d + "/out", errors="replace").read()
    heads = list(re.finditer(r"^(PASSED|FAILED|UNIMPLEMENTED) \((.*)\)$", text, re.M))
    report = {h[2]: (h[1], text[h.end():(heads[i + 1].start() if i + 1 < len(heads) else len(text))]) for i, h in enumerate(heads)}
    # The runner writes this file as its last deed, and ends with 1 when a test failed, else with 0. Anything else is no end
    if ended.returncode not in (0, 1) or not os.path.exists(d + "/results.json"): sys.exit(f"the runner did not come to its end ({ended.returncode}):\n" + text[-3000:])
    whole = {k: {"PASS": "PASSED", "FAIL": "FAILED", "SKIP": "UNIMPLEMENTED"}[v["actual"]] for k, v in json.load(open(d + "/results.json"))["tests"].items()}
    if whole != {k: v[0] for k, v in report.items()} or not whole: sys.exit(f"it tells of {len(whole)} tests in its file and of {len(report)} on its way, or otherwise of the same")
    skipped = [l.split("\t") for l in open(d + "/skipped").read().splitlines()]
    bad, held, excused = [], 0, excuses()
    for name, (how, said) in report.items():
        want = DIFFERS.get(name)
        if name in excused:
            if how == "PASSED": bad.append(f"{name} passes: take it out of bogo-excused.txt")
            elif how != "FAILED" or not re.search(excused[name][1], re.sub(r"\s+", " ", said)): bad.append(f"{name} is excused, but not for this:{said}")
            continue
        if how == "FAILED" and want and want[0] in said: held += 1
        elif how == "FAILED": bad.append(f"{name}{', which is known to differ, but not like this' if want else ''}:{said}")
        elif how == "PASSED" and want: bad.append(f"{name} does not differ any more: take it out of DIFFERS")
    if (ended.returncode == 1) != any(h == "FAILED" for h, _ in report.values()): bad.append(f"the runner ended with {ended.returncode}")
    if not only:
        bad += [f"{name}: there is no such test any more" for name in [*DIFFERS, *excused] if name not in report]
        if len(report) != TESTS: bad.append(f"{len(report)} tests, not {TESTS}")
        if len(report) - len(skipped) != OURS: bad.append(f"{len(report) - len(skipped)} tests about a client of TLS 1.3 were run, not {OURS}")
    left = [n for n, (how, _) in report.items() if how == "UNIMPLEMENTED"]
    if len(left) != len(skipped) or {s[2] for s in skipped} != set(left): bad.append("a test was left out without a reason")
    for (why, n) in collections.Counter(s[0] for s in skipped).most_common(): print(f"{n:6} not run: {why}")
    print(f"{len(report) - len(skipped):6} are about a client of TLS 1.3, and were run:")
    for why, n in collections.Counter(why for name, (why, _) in excused.items() if name in report).most_common(): print(f"{n:6}   need not pass: {why}")
    print(f"{held:6}   answered otherwise than BoringSSL, as DIFFERS says")
    print(f"{sum(h == 'PASSED' for h, _ in report.values()):6} passed, {len(bad)} failed, {len(report)} tests in all")
    for b in bad: print("FAILED", b)
    sys.exit(bool(bad))
main()
