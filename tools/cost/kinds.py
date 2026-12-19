#!/usr/bin/env python3
import subprocess,sys,re
elf,out=sys.argv[1:3]
names=["registers from Cpu","registers to Cpu","PS2 stack load","PS2 stack store","spill load","spill store","pointer check","its branch","+ memory","note","note's address","budget","call/return","branch","load","store","move","constant","push/pop","float/neon","other"]
K={n:i for i,n in enumerate(names)}
L=[l.split() for l in subprocess.run(['arm-linux-gnueabihf-nm','-n',elf],capture_output=True,text=True).stdout.splitlines()]
A=[int(l[0],16) for l in L if len(l)==3 and l[2].startswith('_ZN3gen10f_')]
lo,hi=A[0],A[-1]
p=subprocess.Popen(['arm-linux-gnueabihf-objdump','-d','--no-show-raw-insn','--start-address=0x%x'%lo,'--stop-address=0x%x'%hi,elf],stdout=subprocess.PIPE,text=True)
t=bytearray([255])*((hi-lo)//2+1); checked=False; other={}
mem=re.compile(r'\[(\w+)')
for l in p.stdout:
    c=l.split('\t')
    if len(c)<2 or not l.startswith(' '): continue
    a=int(c[0].strip().rstrip(':'),16); op=c[1].strip(); arg=c[2].split('@')[0].strip() if len(c)>2 else ''
    load=op.startswith(('ldr','ldm','vldr','vld','vldm')); store=op.startswith(('str','stm','vstr','vst'))
    m=mem.search(arg); b=m.group(1) if m else ''
    if op.startswith(('ldm','stm','vldm','vstm')): b=arg.split(',')[0].rstrip('!')
    if '#33554432' in arg: k="pointer check"; checked=True
    elif checked and op.startswith(('bcs','bcc','bhs','blo')): k="its branch"; checked=False
    elif op.startswith('strb') and arg.startswith('fp,'): k="note"
    elif op.startswith('ubfx') and arg.endswith('#10, #15'): k="note's address"
    elif op.startswith('sub') and '#131072' in arg: k="note's address"
    elif (load or store) and b=='fp': k="registers from Cpu" if load else "registers to Cpu"
    elif (load or store) and b=='r8': k="PS2 stack load" if load else "PS2 stack store"
    elif (load or store) and b=='sp': k="spill load" if load else "spill store"
    elif (load or store) and b=='pc': k="constant"
    elif re.search(r'\br9\b',arg): k="budget"
    elif op.startswith('add') and re.search(r'\bsl\b',arg): k="+ memory"
    elif op.startswith(('push','pop','vpush','vpop')): k="push/pop"
    elif op in('bl','blx','bx') or op.startswith(('bl.','bx.')): k="call/return"
    elif load: k="load"
    elif store: k="store"
    elif re.match(r'b(eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?(\.[nw])?$',op) or op.startswith(('cbz','cbnz')): k="branch"
    elif op.startswith('v'): k="float/neon"
    elif op.startswith(('mov','mvn')): k="constant" if '#' in arg else "move"
    else: k="other"; other[op]=other.get(op,0)+1
    t[(a-lo)//2]=K[k]
open(out,'wb').write(t); print('from=0x%x,to=0x%x'%(lo,hi)); print(sorted(other.items(),key=lambda x:-x[1])[:24],file=sys.stderr)
