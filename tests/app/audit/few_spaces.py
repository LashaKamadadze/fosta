"""406: line ends in a letter are one space in the list.  RUN=../audit/few_spaces.py tests/app/withdraw.sh"""
import os, sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
@test("406")
def one_space():
    a = App("sp", size="1280x860"); a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    for n, t, k in (("Plain", "Dear customer,\n\nthe invoice\n\n\n\nfor\tDecember\u00a0 \u00a0now", "plain"), ("Page", "<p>Hi Ana,</p>\n\n<p>shall we</p>\n<div><br></div><div>have &nbsp; &nbsp; lunch</div>", "html")):
        deliver("ana", n, text=t, headers={"Content-Type": f"text/{k}; charset=utf-8"})
        e = until(lambda: a.email(n), 15); p = (e or {}).get("preview"); note(repr(p)); 
        if p is not None: check("  " not in p.replace("\u00a0", " "), f"{n}: one space", p)
    a.do("wait 500"); a.shot("spaces"); a.quit()
sys.exit(kit.run([]))
