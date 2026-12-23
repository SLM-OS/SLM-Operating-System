import sys, re, time; sys.path.insert(0,'docs/evidence/d1-power/tools'); import power_run as pr
s=pr.Shell(sys.argv[1]); f=open(sys.argv[2],'w')
def c(cmd,t=60):
    o=s.cmd(cmd,t); f.write(f'=== {cmd} {time.time():.2f}\n{o}\n'); f.flush(); return o
print(c('imx219')[-300:])
for m in ('auto','fixed'):
    c('clocks '+m); time.sleep(4); b=c('clocks'); print('##',m,re.search(r'emc .*',b)[0])
    o=c('lua /mnt/files/camera_metrics.lua 20 imx219-0',80); print(o[:300],'\n...\n',o[-1500:]); a=c('clocks'); print('after:',re.search(r'emc .*',a)[0])
c('clocks auto')
