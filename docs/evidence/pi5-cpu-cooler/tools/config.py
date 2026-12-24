"""The values of config.json that both drivers use. CONFIG=<file> names another one (test_tools.py)."""
import json
import os
from types import SimpleNamespace


def load(side, probe):
    """A probe boot needs the cooling text only; a counted boot needs every value."""
    path = os.environ.get('CONFIG') or f'{os.path.dirname(os.path.abspath(__file__))}/config.json'
    raw = json.load(open(path))
    c = SimpleNamespace(**raw)
    c.cooling = c.cooling[side]
    missing = [k for k in ('cooling', *(() if probe else ('start_low', 'start_high', 'preheat_s'))) if getattr(c, k) is None]
    if missing or not (probe or c.settled):
        raise SystemExit(f'config.json: not set: {", ".join(missing) or "settled"}')
    c.values = {k: v for k, v in raw.items() if k not in ('_', 'cooling')}
    return c
