import sys,struct
d=open(sys.argv[1],'rb').read()
PR=2112;PPB=64;NB=1024;START=1
def page(p):
    r=d[p*PR:(p+1)*PR]
    return b''.join(r[s*528:s*528+512] for s in range(4)), b''.join(r[s*528+512:s*528+528] for s in range(4))
hdrs=[]
for b in range(NB):
    m,sp=page(b*PPB)
    if m[:5]==b'GNAND':
        op,oop,op2,op21=struct.unpack_from('<HHHH',m,32)
        print('P2LN hdr at phys',b,'rel',b-START,'op',op,'old_op',oop,'old_p2ln',op2,'b26',m[0x26],m[0x27],'blocks',struct.unpack_from('<I',m,40)[0])
        hdrs.append(b)
for b in hdrs:
    rel=b-START
# op blocks: pages starting with LINK/RELINK/P2LN
for b in range(NB):
    m,sp=page(b*PPB)
    if m[:4] in (b'LINK',b'RELI',b'P2LN'):
        print('OP block phys',b)
        for pg in range(PPB):
            m,sp=page(b*PPB+pg)
            if m[0]==0xff: break
            print('  ',pg,m[:8].split(b'\0')[0],struct.unpack_from('<HHHHHH',m,8))
