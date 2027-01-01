import json, os, sys, urllib.request, base64
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/../app/live")
from kit import *
a = Server("ana")
for m in sys.argv[1:]:
    name, _, args = m.partition(" ")
    try: print(name, json.dumps(a.ask(name, **json.loads(args or '{"ids":null}')))[:3000])
    except Exception as e: print(name, "FAILED", e)
