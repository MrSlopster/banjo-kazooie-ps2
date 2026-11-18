import bisect
import sys
syms=[]
for line in open('build/us.v10_ps2/banjo.nm'):
    parts=line.split()
    if len(parts)>=3 and parts[1] in ('T','t','W','w'):
        try: syms.append((int(parts[0],16), parts[2]))
        except Exception: pass
syms.sort()
addrs=[s[0] for s in syms]
pc = int(sys.argv[1], 16)
i=bisect.bisect_right(addrs,pc)-1
nxt = syms[i+1] if i+1 < len(syms) else ('?', 'END')
print(hex(pc),'->',syms[i][1],hex(syms[i][0]), ' next:', hex(nxt[0]), nxt[1])
