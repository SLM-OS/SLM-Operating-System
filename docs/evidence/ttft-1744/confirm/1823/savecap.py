import json,sys
# usage: savecap.py <tool-result file> <out>
t=json.load(open(sys.argv[1]))['result'].replace('\0','\ufffd')
open(sys.argv[2],'w',encoding='utf-8',newline='').write(t)
L=t.split('\n')
print(len(L),'lines; [ERROR]:',[l for l in L if '[ERROR]' in l],'; coldboot:', 'Boot-mode : Coldboot' in t and 'rst_source: 0x0' in t)
