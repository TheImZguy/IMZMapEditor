M=0xFFFFFFFFFFFFFFFF
def rotl(x,r): return ((x<<r)|(x>>(64-r)))&M
def fmix(k):
    k^=k>>33; k=(k*0xff51afd7ed558ccd)&M; k^=k>>33; k=(k*0xc4ceb9fe1a85ec53)&M; k^=k>>33; return k
c1=0x87c37b91114253d5; c2=0x4cf5ad432745937f
def h64(s):
    d=s.lower().encode(); n=len(d); h1=h2=0; nb=n//16
    for i in range(nb):
        k1=int.from_bytes(d[i*16:i*16+8],'little'); k2=int.from_bytes(d[i*16+8:i*16+16],'little')
        k1=(k1*c1)&M; k1=rotl(k1,31); k1=(k1*c2)&M; h1^=k1
        h1=rotl(h1,27); h1=(h1+h2)&M; h1=(h1*5+0x52dce729)&M
        k2=(k2*c2)&M; k2=rotl(k2,33); k2=(k2*c1)&M; h2^=k2
        h2=rotl(h2,31); h2=(h2+h1)&M; h2=(h2*5+0x38495ab5)&M
    t=d[nb*16:]; k1=k2=0
    if len(t)>8:
        k2=int.from_bytes(t[8:],'little'); k2=(k2*c2)&M; k2=rotl(k2,33); k2=(k2*c1)&M; h2^=k2
    if len(t)>0:
        k1=int.from_bytes(t[:8],'little'); k1=(k1*c1)&M; k1=rotl(k1,31); k1=(k1*c2)&M; h1^=k1
    h1^=n; h2^=n; h1=(h1+h2)&M; h2=(h2+h1)&M; h1=fmix(h1); h2=fmix(h2); h1=(h1+h2)&M
    return h1
def joaat(s):
    h=0
    for c in s.lower().encode():
        h=(h+c)&0xFFFFFFFF; h=(h+(h<<10))&0xFFFFFFFF; h^=h>>6
    h=(h+(h<<3))&0xFFFFFFFF; h^=h>>11; h=(h+(h<<15))&0xFFFFFFFF; return h
