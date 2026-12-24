import subprocess
S='<scratch>'
print('operator library inside:',open(f'{S}/wt/series3-c/build/C-jet/operator_library.bin','rb').read() in open('relink/CB.bin','rb').read())
def nm(e): return {l.split()[-1]:int(l.split()[0],16) for l in subprocess.run(['/opt/arm-gnu-toolchain/bin/aarch64-none-elf-nm',e],capture_output=True,text=True).stdout.splitlines() if len(l.split())==3 and l.split()[1] in 'bBdD'}
o,b=nm(f'{S}/wt/series3-o/build/O-jet/slmos.elf'),nm('relink/CB.elf'); print('data symbols not at O:',sorted((hex(b[n]),hex(b[n]-o[n]),n) for n in b if n in o and b[n]!=o[n] and '_ZN' not in n and '.' not in n)[:70]); print('__kernel_end',hex(o['__kernel_end']),hex(b['__kernel_end']))
