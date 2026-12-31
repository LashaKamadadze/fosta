"""What the server does by itself: rules, answers while away, receipts, leaving lists, searching."""
from kit import *
from world import *
import world, http.server, threading, email, email.policy

@test("C07")
def rules():
    a = app[0]
    a.do('do box-new "ana@example.org::Bulletins"')
    becomes(lambda: ana.box("Bulletins"), "a mailbox for them")
    a.do('do rule "Bulletins aside" news@bulletin.example ana@example.org/Bulletins')
    script = lambda: next((s for s in ana.ask("SieveScript/get", ids=None)["list"] if s["isActive"]), None)
    becomes(script, "an active Sieve script is on the server")
    def text_now():  # each version of a script is a blob of its own
        try:
            return ana.blob(script()["blobId"]).decode() if script() else ""
        except RuntimeError:
            return ""
    becomes(lambda: "news@bulletin.example" in text_now(), "with the rule in it")
    text = text_now()
    note("the script: " + " ".join(l for l in text.splitlines() if l and not l.startswith("#"))[:300])
    fresh("Weekly bulletin", frm="News <news@bulletin.example>")
    same(lambda: ana.where("Weekly bulletin"), ["Bulletins"], "the server sorts new mail by it")
    fresh("Not a bulletin")
    same(lambda: ana.where("Not a bulletin"), ["inbox"], "and leaves the rest alone")
    # Another program gives the mailbox another name, and a letter comes before the script has followed: into the same one, and none is made under the old name (1034)
    b = ana.box("Bulletins")
    ana.ask("Mailbox/set", update={b["id"]: {"name": "Newsletters"}})
    deliver("ana", "Bulletin after that", frm="News <news@bulletin.example>")
    same(lambda: ana.where("Bulletin after that"), ["Newsletters"], "a letter right after its mailbox got another name lies in it")
    same(lambda: ana.box("Bulletins"), None, "and the old one is not made again")
    becomes(lambda: "Newsletters" in text_now(), "the script follows")
    a.do('do block "nag@shop.example"')
    until(lambda: "nag@shop.example" in text_now())
    time.sleep(0.5)
    deliver("ana", "Nagging", frm="Shop <nag@shop.example>")
    same(lambda: ana.where("Nagging"), ["junk"], "a blocked sender goes to spam by the server's own hand")
    a.do("cmd undo", "cmd undo")
    becomes(lambda: not script() or "bulletin.example" not in text_now(), "undo takes the rule out of the script")
    # Through the settings, as a person would
    a.do("cmd settings", "wait 300", 'click "Rules" tab', "wait 200", 'click "Add a rule"', "wait 300", 'click "Sender" text', "type special@bulletin.example", 'click "Action" combobox')
    a.tell("wait 200")
    a.shot("rule-editor")
    ok = a.tell('click "Star"')[0]
    a.do("wait 1500")
    check(ok, "a rule that gives a star")
    becomes(lambda: script() and "special@bulletin.example" in text_now(), "a rule made in the settings is on the server")
    fresh("Special bulletin", frm="News <special@bulletin.example>")
    same(lambda: "$flagged" in ana.keywords("Special bulletin"), True, "and gives its star")
    for _ in range(4):  # out of the field, out of the rule, out of the settings
        a.do("key esc", "wait 200")
        if a.tell("check settings closed")[0]: break
    a.do("check settings closed")

@test("O05", "C07")
def vacation():
    a = app[0]
    def script():
        for _ in range(5):
            try: return "".join(ana.blob(x["blobId"]).decode() for x in ana.ask("SieveScript/get", ids=None)["list"] if x["isActive"])
            except RuntimeError: time.sleep(.05)  # replaced between the two questions: Stalwart 1 clears the old one away at once
        return ""
    a.do('do vacation "I am in the mountains." ana@example.org on')
    becomes(lambda: "mountains" in script(), "the vacation reply is on the server, in the script with the rules")
    a.do('do send "beka@example.org::Are you there" ana@example.org')
    becomes(lambda: any("mountains" in json.dumps(e["bodyValues"]) for e in beka.emails(full=True)), "and answers", 15)
    fresh("Special while away", frm="News <special@bulletin.example>")
    same(lambda: "$flagged" in ana.keywords("Special while away"), True, "the rules go on working meanwhile")
    # Switched on by another program, the server's own way
    ana.ask("VacationResponse/set", update={"singleton": {"isEnabled": True, "textBody": "Written on the phone."}})
    note("with the server's own vacation reply on, the active script has our rules: " + str("special@bulletin.example" in script()))
    a.do('do sync "x"', "wait 700")
    a.do('do vacation "I am in the mountains." ana@example.org off')
    becomes(lambda: "special@bulletin.example" in script() and "mountains. " not in script().split("# fosta")[0], "switched off here, only the rules are left")
    v = ana.ask("VacationResponse/get", ids=None)["list"]
    check(not v or not v[0]["isEnabled"], "and the server's own reply is off, too", v)
    n = len(beka.emails())
    a.do('do send "beka@example.org::And now" ana@example.org')
    becomes(lambda: a.email("And now", "ana"), "a letter comes")
    time.sleep(1.5)
    check(not any("phone" in json.dumps(e["bodyValues"]) for e in beka.emails(full=True)), "without an answer")

@test("R16", "W19")
def receipts():
    a = app[0]
    a.do('do send "beka@example.org::Please confirm" ana@example.org receipt')
    becomes(lambda: a.email("Please confirm", "ana"), "a letter that asks for a receipt arrives")
    got = ana.source("Please confirm").decode()
    check("Disposition-Notification-To:" in got, "with the header for it", got[:500])
    a.tell('do body "ana@example.org::Please confirm"')
    same(lambda: "mdn" in a.email("Please confirm", "ana")["flags"], True, "the program knows that it asks")
    a.do('do receipt "ana@example.org::Please confirm"')
    r = until(lambda: next((e for e in beka.emails(full=True) if "Please confirm" in e["subject"] and "beka" not in json.dumps(e["from"])), None), 10)
    if check(r, "the receipt arrives", [e["subject"] for e in beka.emails()]):
        raw = beka.blob(r["blobId"]).decode()
        check("multipart/report" in raw and "message/disposition-notification" in raw and "displayed" in raw, "as RFC 8098 wants it", raw[:600])
    same(lambda: "$mdnsent" in ana.keywords("Please confirm"), True, "and the letter is marked, so that no other device sends another")
    check("mdn" not in a.email("Please confirm", "ana")["flags"], "it is not asked for twice")

@test("R14")
def unsubscribe():
    a = app[0]
    asked = []
    class H(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            asked.append((self.path, self.rfile.read(int(self.headers["Content-Length"] or 0)), dict(self.headers)))
            self.send_response(200); self.send_header("Content-Length", "0"); self.end_headers()
        def do_GET(self):
            asked.append(("GET " + self.path, b"", {})); self.send_response(200); self.send_header("Content-Length", "0"); self.end_headers()
        def log_message(self, *x): pass
    import ssl
    web = http.server.ThreadingHTTPServer(("127.0.0.1", 18555), H)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(os.environ["DIR"] + "/cert.pem", os.environ["DIR"] + "/key.pem")
    web.socket = ctx.wrap_socket(web.socket, server_side=True)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    fresh("One click", frm="List <list@shop.example>", headers={"List-Unsubscribe": "<mailto:leave@shop.example>, <https://localhost:18555/leave/42>", "List-Unsubscribe-Post": "List-Unsubscribe=One-Click"})
    ok, answer = a.tell('do unsubscribe "One click"', 40)
    note(f"one click: {answer}")
    if answer.startswith("yes"):
        check(asked and asked[0][0] == "/leave/42" and asked[0][1] == b"List-Unsubscribe=One-Click", "one POST as RFC 8058 wants it", asked)
        check(asked and not ({"Cookie", "Referer", "Authorization"} & set(asked[0][2])), "that says nothing about us")
    else:
        check("127.0.0.1" in answer or "private" in answer or "this" in answer.lower(), "refused, as the address is on this computer", answer)
    # Only an address: a letter goes there
    fresh("By letter", frm="List <beka@example.org>", headers={"List-Unsubscribe": "<mailto:beka@example.org?subject=leave%2042>"})
    ok, answer = a.tell('do unsubscribe "By letter"', 40)
    check(answer.startswith("yes"), "by letter", answer)
    becomes(lambda: beka.email("leave 42"), "it arrives at the list")
    web.shutdown()

@test("S01", "S02", "S03", "S04")
def searching():
    a = app[0]
    fresh("Needle in a haystack", text="The word is ციცქნა and also wunderkind.\n")
    for q in ("needle", "wunderkind", "ციცქნა", "from:outside subject:needle", "subject:haystack is:unread", "in:inbox haystack"):
        same(lambda: "Needle in a haystack" in a.json("ids " + q)["subjects"], True, f"found by {q}")
    check("Needle in a haystack" not in a.json("ids -needle haystack")["subjects"], "not by its opposite")
    a.do('do search-save "Haystacks" subject:haystack')
    a.do("cmd search", "wait 100", "type haystack", "key enter", "wait 500")
    a.do('expect "Outside, Needle in a haystack"')
    a.shot("search")
    a.do("key esc", "wait 100")
    a.tell("key esc")
    a.do('click "Haystacks"', "wait 300", 'expect "Outside, Needle in a haystack"')
