"""Chromium without a window, through its debugging port: loads a letter, answers every request itself
(pictures of the collection, nothing else), and tells where each word, picture and box is."""
import base64, json, os, re, subprocess, tempfile, time, urllib.request
import websocket  # python3Packages.websocket-client

JS = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "measure.js")).read()


class Chrome:
    def __init__(self, img_dir, fonts, size=16):
        self.img, self.fonts, self.n, self.asked = img_dir, fonts, 0, []
        exe = os.environ.get("CHROME") or next(iter(__import__("glob").glob("/nix/store/*-playwright-chromium-headless-shell/chrome-headless-shell-linux64/chrome-headless-shell")))
        self.dir = tempfile.TemporaryDirectory()
        self.p = subprocess.Popen([exe, "--headless", "--no-sandbox", "--disable-gpu", "--hide-scrollbars", "--remote-debugging-port=0", "--remote-allow-origins=*", "--force-color-profile=srgb", f"--blink-settings=defaultFontSize={size},defaultFixedFontSize={size}",
                                   "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1", "--user-data-dir=" + self.dir.name, "about:blank"], stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True)
        for line in self.p.stderr:
            m = re.search(r"ws://127\.0\.0\.1:(\d+)/", line)
            if m:
                break
        import threading
        threading.Thread(target=lambda: [None for _ in self.p.stderr], daemon=True).start()
        tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{m[1]}/json"))
        self.ws = websocket.create_connection(next(t for t in tabs if t["type"] == "page")["webSocketDebuggerUrl"], max_size=None, timeout=90)
        self.do("Page.enable")
        self.do("Fetch.enable", patterns=[{"urlPattern": "*"}])
        self.loaded = False

    def handle(self, m):
        if m.get("method") == "Page.loadEventFired":
            self.loaded = True
        elif m.get("method") == "Fetch.requestPaused":
            q = m["params"]
            url = q["request"]["url"]
            if url.startswith("http://letter.example/"):
                self.send("Fetch.fulfillRequest", requestId=q["requestId"], responseCode=200, responseHeaders=[{"name": "Content-Type", "value": "text/html; charset=utf-8"}], body=base64.b64encode(self.page).decode())
                return
            name = url.split("?")[0].rsplit("/", 1)[-1].split("@")[0]
            f = os.path.join(self.img, name)
            if not url.startswith("data:"):
                self.asked.append(url)
            if name and os.path.isfile(f):
                kind = {"svg": "image/svg+xml", "jpg": "image/jpeg"}.get(name.rsplit(".", 1)[-1], "image/" + name.rsplit(".", 1)[-1])
                self.send("Fetch.fulfillRequest", requestId=q["requestId"], responseCode=200, responseHeaders=[{"name": "Content-Type", "value": kind}], body=base64.b64encode(open(f, "rb").read()).decode())
            elif url.startswith("data:"):
                self.send("Fetch.continueRequest", requestId=q["requestId"])
            else:
                self.send("Fetch.failRequest", requestId=q["requestId"], errorReason="Failed")

    def send(self, method, **params):
        self.n += 1
        self.ws.send(json.dumps({"id": self.n, "method": method, "params": params}))
        return self.n

    def do(self, method, **params):
        i = self.send(method, **params)
        while True:
            m = json.loads(self.ws.recv())
            if m.get("id") == i:
                if "error" in m:
                    raise RuntimeError(f"{method}: {m['error']}")
                return m["result"]
            self.handle(m)

    def show(self, html, width, png, designed=True, dark=False, own_fonts=True, body_size=15):
        """html: text of the letter. Returns what measure.js found."""
        head = re.match(r"\s*(<!doctype[^>]*>)", html, re.I)
        line = "normal" if designed else "1.5"
        measure = "" if designed else "max-width:669.6px;"  # plain letters keep to a line one can read: doc_layout
        # Without a doctype tables start over; from the reader's size and line, not the browser's
        strict = head and not re.search(r"html 4\.0?1? ?transitional[^>]*\"\s*>|html 3|html 4\.0 ", head[1], re.I)
        quirk = "" if strict else f":where(table){{font-size:{body_size}px;line-height:{line}}}"
        pre = (head[1] if head else "") + f"<style>:where(html){{background:#fff;font-size:{body_size}px;font-family:Inter;line-height:{line};color:#17202c}}:where(body){{margin:0;{measure}}}{quirk}pre{{white-space:pre-wrap}}:where(a){{color:#1c5c9e}}code,kbd,samp,tt,pre{{font-size:.9em}}pre code,pre tt,pre samp{{font-size:1em}}</style>"
        self.page = (pre + html.replace("cid:", "http://cid.example/m/")).encode()
        self.do("Emulation.setDeviceMetricsOverride", width=width, height=900, deviceScaleFactor=1, mobile=False)
        self.do("Emulation.setEmulatedMedia", features=[{"name": "prefers-color-scheme", "value": "dark" if dark else "light"}])
        self.do("Emulation.setScriptExecutionDisabled", value=True)
        self.loaded = False
        self.do("Page.navigate", url="http://letter.example/x.html")
        end = time.time() + 40
        while not self.loaded and time.time() < end:
            self.handle(json.loads(self.ws.recv()))
        self.do("Emulation.setScriptExecutionDisabled", value=False)
        r = self.do("Runtime.evaluate", expression=JS + f"\nmeasure({json.dumps(self.fonts if own_fonts else None)})", returnByValue=True)
        if "exceptionDetails" in r:
            raise RuntimeError(r["exceptionDetails"])
        out = r["result"]["value"]
        h = min(int(out["h"]) + 1, 5000)
        shot = self.do("Page.captureScreenshot", format="png", captureBeyondViewport=True, clip={"x": 0, "y": 0, "width": max(out["w"], width), "height": max(h, 1), "scale": 1})
        open(png, "wb").write(base64.b64decode(shot["data"]))
        return out

    def close(self):
        self.p.terminate()
        self.p.wait()
        self.dir.cleanup()
