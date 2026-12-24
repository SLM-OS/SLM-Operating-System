#!/usr/bin/env python3
"""usage: pi5_upload.py <ip>   SmolLM2 into the RAM of a Pi 5 at the shell, with slm-xload.py.
Paced to 1.5 MB/s with a small send buffer, as in neon-decode-1544/tools/pi_decode.py:
unpaced uploads to the Pi 5 collapse on many boots (#1425)."""
import hashlib
import importlib.util
import os
import socket
import sys
import time

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../../..'))
MODEL = os.path.expanduser('~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf')
SO_MAX_PACING_RATE = 47

spec = importlib.util.spec_from_file_location('xload', f'{REPO}/scripts/tools/slm-xload.py')
xload = importlib.util.module_from_spec(spec)
sys.modules['xload'] = xload
spec.loader.exec_module(xload)


def send(sock, path, _size):
    sock.setsockopt(socket.SOL_SOCKET, SO_MAX_PACING_RATE, 1_500_000)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 6144)
    old = sock.gettimeout()
    sock.settimeout(15)  # a stalled upload is an error
    with open(path, 'rb') as f:
        while c := f.read(8192):
            sock.sendall(c.replace(b'\xff', b'\xff\xff'))
    sock.settimeout(old)


xload.stream_payload = send
print('model sha256', hashlib.sha256(open(MODEL, 'rb').read()).hexdigest())
sys.argv = ['xload', sys.argv[1], 'smol', MODEL, '--connect-timeout', '60']
t = time.time()
rc = xload.main()
print(f'upload rc={rc} in {time.time() - t:.0f} s')
sys.exit(rc)
