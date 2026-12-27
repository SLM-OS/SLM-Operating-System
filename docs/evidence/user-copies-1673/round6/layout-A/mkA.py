# mkA.py: writes h/link-A.txt (H's link line with the objects #1918 or round 2 changed in size moved to
# the end of the object list, and a padding object of the object's size in R in each one's old place)
# and the padding sources pads/padNN.S.
import re, os, subprocess
OBJ = 'CMakeFiles/slmos.elf.dir/kernel/'
moved = ['src/shell.c', 'src/shell_session.c', 'src/session_reap.c', 'src/shell_fs.c', 'src/kill_defer.c',
         'fs/littlefs_slm.c', 'src/shell_io_tcp.c', 'src/tcp_shell_server.c', 'tests/test_syscall.c']
rsize = {}
for l in open('text-R.txt'):
    a, s, sec, *f = l.split()
    if sec == '.text' and f: rsize[f[0]] = int(s, 16)
words = open('h/CMakeFiles/slmos.elf.dir/link.txt').read().split()
os.makedirs('h/pads', exist_ok=True)
out = []; tail = []; log = []
for w in words:
    m = [x for x in moved if w == OBJ + x + '.obj']
    if m:
        tail.append(w)
        if w in rsize:
            hdr = subprocess.run(['/opt/arm-gnu-toolchain/bin/aarch64-none-elf-objdump', '-h', 'h/' + w], capture_output=True, text=True).stdout
            al = int(re.search(r'\s\.text\s+\S+\s+\S+\s+\S+\s+\S+\s+2\*\*(\d+)', hdr).group(1))
            n = len(log); src = f'h/pads/pad{n:02d}.S'
            open(src, 'w').write(f'/* stands where {m[0]} stood: {rsize[w]} bytes, its .text size in R */\n\t.text\n\t.balign {1 << al}\n\t.globl layout_a_pad_{n:02d}\nlayout_a_pad_{n:02d}:\n\t.space {rsize[w]}\n')
            subprocess.run(['/opt/arm-gnu-toolchain/bin/aarch64-none-elf-gcc', '-c', '-mcpu=cortex-a76', src, '-o', src[:-2] + '.o'], check=True)
            out.append('pads/' + os.path.basename(src)[:-2] + '.o'); log.append(f'pad{n:02d}.o  {rsize[w]:6d} bytes  align {1 << al:3d}  in place of {m[0]}')
        else:
            log.append(f'(no pad)  not in R                  {m[0]}')
        continue
    if tail and re.search(r'\.a$', w) and not any(t in out for t in tail):
        out.extend(tail)
    out.append(w)
assert all(t in out for t in tail)
open('h/link-A.txt', 'w').write(' '.join(out) + '\n'); open('pads.txt', 'w').write('\n'.join(log) + '\n'); print('\n'.join(log))
