#!/usr/bin/env python3
"""The request sequences of the step 0 pressure scenario (#1534).

A sequence is a list of (tenant, max tokens, prompt). The next request stays on the
same tenant with probability 0.4, else the tenant is drawn from WEIGHTS. All draws come
from random.Random(f"{board}/{seed}"), so a seed always gives the same sequence.
Seed 1 is the measured workload; other seeds are for traces only.

usage: workload.py <jetson|pi> <seed> [requests]   prints the sequence"""
import random
import sys

STAY = 0.4
WEIGHTS = {'jetson': [('qwen', 45), ('llama', 25), ('smol', 30)],
           'pi': [('a', 50), ('b', 30), ('c', 20)]}
PROMPTS = [
    'Explain in two sentences what a page table is.',
    'Name three differences between TCP and UDP.',
    'Write a short note asking a colleague to review a patch.',
    'What does a cache line do?',
    'Summarize why the sky looks blue.',
    'List four uses for a single-board computer at home.',
    'How does a thermostat decide when to switch on the heating?',
    'Give one example of a deadlock and how to avoid it.',
    'What is the capital of Norway, and what is it known for?',
    'Describe how a binary search works to someone who has never programmed.',
    'Why do computers use hexadecimal numbers?',
    'Suggest a name for a small robot that waters plants, and say why.',
]


def requests(board, seed, n=12):
    r = random.Random(f'{board}/{seed}')
    names, w = zip(*WEIGHTS[board])
    out, cur = [], r.choices(names, w)[0]
    for _ in range(n):
        if out and r.random() > STAY:
            cur = r.choices(names, w)[0]
        out.append((cur, r.randint(12, 40), r.choice(PROMPTS)))
    return out


if __name__ == '__main__':
    for q in requests(sys.argv[1], int(sys.argv[2]), int(sys.argv[3]) if len(sys.argv) > 3 else 12):
        print(q)
