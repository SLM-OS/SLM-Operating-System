#!/usr/bin/env python3
"""scripts/tools/slm-xload.py with the payload paced to RATE bytes/s in small writes,
because a full-speed upload to the Pi 5 collapses on many boots (#1425). Same arguments."""
import importlib.util
import os
import sys
import time

RATE, CHUNK = 450_000, 8192
p = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../../scripts/tools/slm-xload.py')
spec = importlib.util.spec_from_file_location('slm_xload', p)
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


def paced(sock, path, size):
    sent, t0, last = 0, time.time(), 0
    with open(path, 'rb') as f:
        while chunk := f.read(CHUNK):
            sock.sendall(chunk.replace(b'\xff', b'\xff\xff'))
            sent += len(chunk)
            time.sleep(max(0, t0 + sent / RATE - time.time()))
            if time.time() - last > 20:
                last = time.time()
                print(f'  {sent}/{size} {sent / (last - t0 + 1e-9) / 1e6:.2f} MB/s', flush=True)


m.stream_payload = paced
sys.exit(m.main())
