import sys, struct
src, dst = sys.argv[1], sys.argv[2]
hdr=None; S=[]; O=[]; P=[]; B=[]; payload=''
for line in open(src):
    t=line.split()
    if not t: continue
    if t[0]=='C':
        kv=dict(x.split('=') for x in t[1:]); hdr=(int(kv['blocks']),int(kv['probe_dur']),int(kv['probe_flt']))
    elif t[0]=='S': S.append(tuple(int(x) for x in t[1:6]))
    elif t[0]=='O': O.append(tuple(int(x) for x in t[1:7]))
    elif t[0]=='B': B.append(t[2])
    elif t[0]=='P': P.append(t[1:])
    elif len(t)==1 and all(c in '0123456789abcdef' for c in t[0]): payload=t[0]
with open(dst,'wb') as f:
    f.write(struct.pack('<4I',hdr[0],hdr[1],hdr[2],len(S)))
    for e,d,flt,g,fl in S: f.write(struct.pack('<IHBBHH',e,d,fl,g,hdr[0],flt))
    for e,d,flt,g,fl,fb in O: f.write(struct.pack('<IHBBHH',e,d,fl,g,fb,flt))
want=' '.join('%02x'%(int(payload[i:i+2],16)^0xaa) for i in range(0,len(payload),2))
print('want:',want); print('harness got:',' '.join(B)[:120])
