import re, subprocess, sys
L = [l.rstrip() for l in open(sys.argv[1]) if l.strip()]
lab = {re.match(r'(\.L\d+):', l)[1]: i for i, l in enumerate(L) if re.match(r'\.L\d+:', l)}
loops = []
for i, l in enumerate(L):
    m = re.search(r'\bb(?:ne|eq|hi|ls|cs|cc|gt|lt|ge|le|pl|mi)?(?:\.n|\.w)?\s+(\.L\d+)|cbn?z\s+\w+,\s*(\.L\d+)', l)
    if m:
        t = m[1] or m[2]
        if t in lab and lab[t] < i: loops.append((i - lab[t], lab[t], i))
want = [x for x in loops if any('vdiv' in L[k] for k in range(x[1], x[2] + 1))]
n, a, b = min(want)
body = [re.sub(r'@.*', '', l) for l in L[a:b + 1]]
ins = [l for l in body if not l.endswith(':')]
kinds = {}
for l in ins:
    op = l.split()[0]
    k = 'vmem' if re.match(r'v(ld|st)', op) else 'vmove' if op.startswith('vmov') else 'varith' if op.startswith('v') else 'mem' if re.match(r'(ldr|str|ldm|stm)', op) else 'branch' if op.startswith('b') and not op.startswith('bic') or op.startswith('cb') else 'int'
    kinds[k] = kinds.get(k, 0) + 1
print(len(ins), 'instructions per vertex', kinds)
text = '\t.syntax unified\n\t.arm\n\t.fpu neon\n# LLVM-MCA-BEGIN loop\n' + '\n'.join(re.sub(r'\.L\d+', 'loop', l) if not l.endswith(':') else ('loop:' if i == 0 else '') for i, l in enumerate(body) if not re.match(r'\s+it', l)) + '\n# LLVM-MCA-END\n'
open('/opt/gt4gxm/gt4vita/out/loop.s', 'w').write(text)
r = subprocess.run(['llvm-mca-18', '-mtriple=armv7a-none-eabihf', '-mcpu=cortex-a9', '-iterations=100', '/opt/gt4gxm/gt4vita/out/loop.s'], capture_output=True, text=True)
print('\n'.join((r.stdout or r.stderr).splitlines()[:14]))
if len(sys.argv) > 2: print('\n'.join(body))
