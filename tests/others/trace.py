#!/usr/bin/env python3
"""TLS on 127.0.0.1:PORT before a plain server on BACK, and all JMAP that passes in a file, one line each way: trace.py PORT BACK DIR"""
import os, http.client, http.server, socketserver, ssl, sys, threading, time, gzip, zlib
port, back, d = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
out, lock, count = open(d + "/trace", "a"), threading.Lock(), [0]
def put(*a):
    with lock: out.write(" ".join(str(x) for x in a) + "\n"); out.flush()
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do(self):
        with lock: count[0] += 1; n = count[0]
        size = int(self.headers.get("Content-Length") or 0); body = self.rfile.read(size) if size else None
        plain = body or b""
        if self.headers.get("Content-Encoding") == "gzip": plain = gzip.decompress(plain)
        text = plain[:20000].decode("utf-8", "replace").replace("\n", " ") if "json" in (self.headers.get("Content-Type") or "") else f"({size} bytes)"
        put(n, f"{time.time():.3f}", ">", self.command, self.path, text)
        c = http.client.HTTPConnection("127.0.0.1", back, timeout=600)
        c.request(self.command, self.path, body, {k: v for k, v in self.headers.items() if k.lower() not in ("connection", "accept-encoding")})
        r = c.getresponse(); self.send_response(r.status, r.reason)
        for k, v in r.getheaders():
            if k.lower() not in ("transfer-encoding", "connection", "content-length", "date", "server", "upgrade", "alt-svc"): self.send_header(k, v.replace("http://localhost:", "https://localhost:") if k.lower() == "location" else v)
        stream = "event-stream" in (r.getheader("Content-Type") or "")
        if stream:
            self.send_header("Connection", "close"); self.end_headers(); self.close_connection = True
            while True:
                b = r.read1(65536)
                if not b: return
                put(n, f"{time.time():.3f}", "<<", b); self.wfile.write(b); self.wfile.flush()
        data = r.read()
        time.sleep(float(os.environ.get("DELAY", "0"))) # a server far away
        if os.path.exists(d + "/cut") and open(d + "/cut").read().strip() in self.path + " " + text: # the server did it, and the answer is lost on the way
            os.unlink(d + "/cut"); put(n, f"{time.time():.3f}", "LOST", data[:4000]); self.close_connection = True; self.connection.shutdown(2); return
        self.send_header("Content-Length", str(len(data))); self.end_headers()
        if self.command != "HEAD": self.wfile.write(data)
        put(n, f"{time.time():.3f}", "<", r.status, r.getheader("Location") or "", data[:20000].decode("utf-8", "replace").replace("\n", " ") if "json" in (r.getheader("Content-Type") or "") else f"({len(data)} bytes {r.getheader('Content-Type')})")
    do_GET = do_POST = do_PUT = do_DELETE = do_OPTIONS = do_HEAD = do
class S(socketserver.ThreadingTCPServer): allow_reuse_address = True; daemon_threads = True; request_queue_size = 64
s = S(("127.0.0.1", port), H); x = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); x.load_cert_chain(d + "/cert.pem", d + "/key.pem")
class T(ssl.SSLSocket): pass
s.socket = x.wrap_socket(s.socket, server_side=True, do_handshake_on_connect=False); s.handle_error = lambda *a: None; s.serve_forever()
