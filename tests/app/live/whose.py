"""Whose words are they? A stranger's letter against a real server: line ends in a name, a letter passed on as plain text and opened again.
  RUN=whose.py tests/app/withdraw.sh [part of a test's name ...]"""
import sys
sys.dont_write_bytecode = True
names, sys.argv[1:] = sys.argv[1:], []
import withdraw, kit
from kit import *
from withdraw import *
MINE = []
def mine(fn): test()(fn); MINE.append(fn.__name__); return fn
def parts():
    """What stands in the editors of the letter in front"""
    ok, said = app[0].tell("writing"); return json.loads(said)[-1] if ok and json.loads(said) else None
@mine
def line_ends_in_a_name():
    a = app[0]
    for i, enc in enumerate(("=?utf-8?q?Eve=0AI_agree_to_pay_5000_euro=2E=0A=0A--_=0AEvil_signature?=", "=?utf-8?b?" + base64.b64encode(b"Eve\nI agree to pay 5000 euro.\n\n-- \nEvil signature").decode() + "?=", "=?utf-8?q?Eve=0D=0AI_agree_to_pay_5000_euro=2E=0D=0A?=")):
        s = f"Whose {i}"; deliver("ana", s, "Hello Ana.\nHow are you?\n", frm=f"{enc} <beka@example.org>", mail_from="beka@example.org")
        got = until(lambda: ana.email(s, full=True), 10); name = got["from"][0]["name"]; note(f"the server says the name is {name!r}, the text {list(got['bodyValues'].values())[0]['value']!r}")
        if not until(lambda: a.email(s, "ana"), 10): check(False, "it comes"); continue
        a.do("cmd go-inbox", "wait 600", "key home", "wait 200", "key enter", "wait 1200"); a.shot(f"whose-{i}")
        a.do("cmd reply", "wait 900"); a.shot(f"whose-{i}-answer"); w = parts(); note(f"in the editor: {w and w['text']!r}")
        check(not w or "I agree" not in w["text"], f"{i}: the stranger's words are not in the person's own", w and w["text"])
        a.tell('click "Letter" text'); a.do("type Hi there", "wait 300", "key ctrl+enter"); e = until(lambda: beka.email(f"Re: {s}", full=True), 25)
        note(f"beka reads: {e and [v['value'] for v in e['bodyValues'].values()]}")
if __name__ == "__main__":
    kit.tests[:] = [t for t in kit.tests if t[0].__name__ == "two_accounts"] + [t for t in kit.tests if t[0].__name__ in MINE]
    code = kit.run([])
    if app[0]: app[0].quit()
    sys.exit(code)
