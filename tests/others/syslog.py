#!/usr/bin/env python3
"""Takes what programs say to /dev/log, into a file: syslog.py SOCKET FILE"""
import os, re, socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM); s.bind(sys.argv[1]); os.chmod(sys.argv[1], 0o777)
with open(sys.argv[2], "ab", buffering=0) as f:
    while True: f.write(re.sub(rb"^<\d+>", b"", s.recv(65536)).rstrip(b"\0\n") + b"\n")
