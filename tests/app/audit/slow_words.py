"""390, 393: letters made to take for ever (1 MB of an unclosed <title>, of <x=">, of &aaaaaa) while a rule asks for words of the text: does the window
go on?  RUN=../audit/slow_words.py tests/app/withdraw.sh"""
import os, sys, time
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../live"))
from kit import *
import kit
ana = Server("ana")
@test("390")
def words_that_never_end():
    a = App("slow", size="1400x1000")
    a.do('expect "Welcome to Fosta"'); sign_in(a, "ana"); agree(a)
    becomes(lambda: a.tell('expect "Open the inbox"')[0], "ana is in", 20); a.do("wait 300", 'click "Open the inbox"', "wait 300")
    n = int(os.environ.get("LETTER_KB", 512)) << 10; fold = lambda s: "\n".join(s[i:i + 900] for i in range(0, len(s), 900))
    for name, text in (("Title", "<title>" * (n // 7)), ("Style", "<style>" * (n // 7)), ("Quote", '<x=">' * (n // 5)), ("Amps", "&aaaaaa" * (n // 7))):
        t = time.time(); deliver("ana", name, text=fold(text), headers={"Content-Type": "text/html; charset=utf-8"})
        got = until(lambda: a.email(name), 60); t = time.time() - t
        t2 = time.time(); a.tell(f'click "Outside, {name}"', 120); a.tell("wait 50", 120); t2 = time.time() - t2
        note(f"{name}: there after {t:.2f} s, opened in {t2:.2f} s"); check(got and t2 < 1.5, f"{name}: the window goes on", t2)
    a.do("cmd settings", 'click "Rules" tab', 'click "Add a rule"', "wait 300"); a.shot("slow-rule")
    a.tell('click 551 294'); a.do("wait 200"); a.shot("slow-menu")
    ok = a.tell('click "Text" menuitem')[0] or a.tell('click "Words in the text" menuitem')[0] or a.tell('click "Body" menuitem')[0]
    t = time.time(); a.tell("click 945 294", 170); a.tell("type zeppelin", 170); a.tell("wait 50", 170); t = time.time() - t
    a.shot("slow-typed"); note(f"Text chosen {ok}; typing eight letters into the rule took {t:.2f} s"); check(t < 6, "typing into a rule about the text", t)
    a.p.kill()
sys.exit(kit.run([]))
