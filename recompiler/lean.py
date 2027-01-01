#!/usr/bin/env python3
"""Lean MIPS R5900 -> C translator for SLUS_217.02.
Registers live in C locals and reach the shared context only at calls and returns, following the game's own
calling convention. Functions using anything unsupported (vector maths, system instructions) are skipped and
left to hand-written versions in src/. Usage: lean.py SLUS_217.02 OUTDIR [hexaddr ...]"""
import struct,os,sys,collections,re
HERE=os.path.dirname(os.path.abspath(__file__));RAW=open(sys.argv[1],'rb').read()[0x80:0x80+0x255f80];B=0x100000
F=[l.strip().split(',') for l in open(os.path.join(HERE,'functions.csv')).readlines()[1:]];F=[(int(s,16),int(e,16),n) for n,s,e,_ in F];START={s:(e,n) for s,e,n in F}
START[0x136c10]=(0x136c98,'vsync_thread');START[0x136ca0]=(0x136db0,'vsync_handler') # two functions the map had merged
def W(a):return struct.unpack_from('<I',RAW,a-B)[0]
def sx(v):return v-0x10000 if v&0x8000 else v
SREG=set(range(16,24))|{28,29,30,31};ARGS=set(range(4,12))|{25};FS=set(range(20,32));FA=set(range(12,20))
class Skip(Exception):pass
def r(n):return '0ull' if n==0 else 'r%d'%n
def lo(n):return '0' if n==0 else '(int32_t)r%d'%n
def u32(n):return '0u' if n==0 else '(uint32_t)r%d'%n
class Fn:
    def __init__(s,a):
        s.s=a;s.e,s.n=START[a];s.used=set();s.fused=set();s.calls=set();s.labels=set();s.tables={};s.tailr=set();s.vw=set();s.vacc=False;s.hasq=False;s.hasi=False
    def rd(s,*n):s.used.update(x for x in n if x)
    def set(s,d,e):
        if d==0:return ''
        s.used.add(d);return 'r%d=%s;'%(d,e)
    def s32(s,d,e):return s.set(d,'(uint64_t)(int64_t)(int32_t)(%s)'%e)
    # one plain (non-control) instruction -> (C text, gprs written, fprs written)
    def ins(s,a):
        x=W(a);o=x>>26;rs=(x>>21)&31;rt=(x>>16)&31;rd=(x>>11)&31;sa=(x>>6)&31;f=x&63;im=x&0xffff;si=sx(im)
        if x==0:return '',(),()
        def ad():
            s.rd(rs);b=u32(rs);t=b if si==0 else '%s%+d'%(b,si)
            return ('S' if rs==29 else ''),'(uint32_t)(%s)'%t
        if o==0:
            s.rd(rs,rt)
            T={0:('i','%s<<%d'%(u32(rt),sa)),2:('i','%s>>%d'%(u32(rt),sa)),3:('i','%s>>%d'%(lo(rt),sa)),4:('i','%s<<(%s&31)'%(u32(rt),u32(rs))),6:('i','%s>>(%s&31)'%(u32(rt),u32(rs))),7:('i','%s>>(%s&31)'%(lo(rt),u32(rs))),
             0x20:('i','%s+%s'%(u32(rs),u32(rt))),0x21:('i','%s+%s'%(u32(rs),u32(rt))),0x22:('i','%s-%s'%(u32(rs),u32(rt))),0x23:('i','%s-%s'%(u32(rs),u32(rt))),
             0x24:('q','%s&%s'%(r(rs),r(rt))),0x25:('q','%s|%s'%(r(rs),r(rt))),0x26:('q','%s^%s'%(r(rs),r(rt))),0x27:('q','~(%s|%s)'%(r(rs),r(rt))),
             0x2a:('q','(int64_t)%s<(int64_t)%s'%(r(rs),r(rt))),0x2b:('q','%s<%s'%(r(rs),r(rt))),0x2c:('q','%s+%s'%(r(rs),r(rt))),0x2d:('q','%s+%s'%(r(rs),r(rt)) if rs and rt else r(rs or rt)),0x2e:('q','%s-%s'%(r(rs),r(rt))),0x2f:('q','%s-%s'%(r(rs),r(rt))),
             0x38:('q','%s<<%d'%(r(rt),sa)),0x3a:('q','%s>>%d'%(r(rt),sa)),0x3b:('q','(uint64_t)((int64_t)%s>>%d)'%(r(rt),sa)),0x3c:('q','%s<<%d'%(r(rt),sa+32)),0x3e:('q','%s>>%d'%(r(rt),sa+32)),0x3f:('q','(uint64_t)((int64_t)%s>>%d)'%(r(rt),sa+32)),
             0x14:('q','%s<<(%s&63)'%(r(rt),u32(rs))),0x16:('q','%s>>(%s&63)'%(r(rt),u32(rs))),0x17:('q','(uint64_t)((int64_t)%s>>(%s&63))'%(r(rt),u32(rs))),
             0x10:('q','hi'),0x12:('q','lo')}
            if f in T:
                k,e=T[f];return (s.s32 if k=='i' else s.set)(rd,e),(rd,),()
            if f==0xa:s.rd(rd);return ('if(%s==0){%s}'%(r(rt),s.set(rd,r(rs))),(rd,),())
            if f==0xb:s.rd(rd);return ('if(%s!=0){%s}'%(r(rt),s.set(rd,r(rs))),(rd,),())
            if f==0x11:return 'hi=%s;'%r(rs),(),()
            if f==0x13:return 'lo=%s;'%r(rs),(),()
            if f==0x18:return '{int64_t m=(int64_t)%s*%s;lo=(int64_t)(int32_t)m;hi=(int64_t)(int32_t)(m>>32);}%s'%(lo(rs),lo(rt),s.set(rd,'lo')),(rd,),()
            if f==0x19:return '{uint64_t m=(uint64_t)%s*%s;lo=(int64_t)(int32_t)m;hi=(int64_t)(int32_t)(m>>32);}%s'%(u32(rs),u32(rt),s.set(rd,'lo')),(rd,),()
            if f==0x1a:return 'L_DIV(%s,%s,lo,hi);'%(lo(rs),lo(rt)),(),()
            if f==0x1b:return 'L_DIVU(%s,%s,lo,hi);'%(u32(rs),u32(rt)),(),()
            if f==0xf:return '',(),()
            if f==0x0d:return '',(),() # break after a division check: unreachable in working code
            raise Skip('special %02x'%f)
        if o in(8,9):s.rd(rs);return s.s32(rt,'%s%+d'%(u32(rs),si) if rs else str(si)),(rt,),()
        if o in(0x18,0x19):s.rd(rs);return s.set(rt,'%s+(uint64_t)(int64_t)%d'%(r(rs),si)),(rt,),()
        if o==0xa:s.rd(rs);return s.set(rt,'(int64_t)%s<%d'%(r(rs),si)),(rt,),()
        if o==0xb:s.rd(rs);return s.set(rt,'%s<(uint64_t)(int64_t)%d'%(r(rs),si)),(rt,),()
        if o==0xc:s.rd(rs);return s.set(rt,'%s&%du'%(r(rs),im)),(rt,),()
        if o==0xd:s.rd(rs);return s.set(rt,'%s|%du'%(r(rs),im)),(rt,),()
        if o==0xe:s.rd(rs);return s.set(rt,'%s^%du'%(r(rs),im)),(rt,),()
        if o==0xf:return s.s32(rt,'0x%xu'%(im<<16)),(rt,),()
        L={0x20:('int64_t','int8_t','R8'),0x21:('int64_t','int16_t','R16'),0x23:('int64_t','int32_t','R32'),0x24:('uint64_t','uint8_t','R8'),0x25:('uint64_t','uint16_t','R16'),0x27:('uint64_t','uint32_t','R32'),0x37:('uint64_t','uint64_t','R64')}
        if o in L:
            sp,t=ad();w,c,m=L[o]
            if rt==0:return '',(),()
            return s.set(rt,'(uint64_t)(%s)(%s)%s%s(%s)'%(w,c,m,sp,t)),(rt,),()
        S={0x28:('uint8_t','W8'),0x29:('uint16_t','W16'),0x2b:('uint32_t','W32'),0x3f:('uint64_t','W64')}
        if o in S:sp,t=ad();s.rd(rt);return '%s%s(%s,(%s)%s);'%(S[o][1],sp,t,S[o][0],r(rt)),(),()
        if o==0x31:sp,t=ad();s.fused.add(rt);return 'f%d=RF%s(%s);'%(rt,sp,t),(),(rt,)
        if o==0x39:sp,t=ad();s.fused.add(rt);return 'WF%s(%s,f%d);'%(sp,t,rt),(),()
        if o==0x1e:
            sp,t=ad();s.used.add(rt) if rt else None
            return ('{uint32_t q=%s&~15u;%s%s}'%(t,'' if rt==0 else 'uint64_t h=R64%s(q+8);'%sp,'' if rt==0 else 'r%d=R64%s(q);HI(%d)=h;'%(rt,sp,rt))),(rt,),()
        if o==0x1f:sp,t=ad();s.rd(rt);return '{uint32_t q=%s&~15u;W64%s(q,%s);W64%s(q+8,%s);}'%(t,sp,r(rt),sp,'HI(%d)'%rt if rt else '0'),(),()
        U={0x22:'LWL',0x26:'LWR',0x1a:'LDL',0x1b:'LDR'}
        if o in U:sp,t=ad();s.rd(rt);return s.set(rt,'L_%s(ram,ctx,%s,%s)'%(U[o],t,r(rt))),(rt,),()
        V={0x2a:'SWL',0x2e:'SWR',0x2c:'SDL',0x2d:'SDR'}
        if o in V:sp,t=ad();s.rd(rt);return 'L_%s(ram,ctx,%s,%s);'%(V[o],t,r(rt)),(),()
        if o in(0x2f,0x33):return '',(),()
        if x in(0x42000038,0x42000039):return '',(),() # ei / di: interrupts are delivered at safe points
        if o==0x11:
            fm=rs;fs=rd;ft=rt;fd=sa
            if fm==0:s.fused.add(fs);return s.set(rt,'(uint64_t)(int64_t)L_F2I(f%d)'%fs),(rt,),()
            if fm==4:s.fused.add(fs);s.rd(rt);return 'f%d=L_I2F(%s);'%(fs,u32(rt)),(),(fs,)
            if fm==20 and f==0x20:s.fused.update((fs,fd));return 'f%d=L_CVTS(L_F2I(f%d));'%(fd,fs),(),(fd,)
            if fm==16:
                s.fused.update((fs,ft,fd))
                if f==0x24:return 'f%d=L_I2F((uint32_t)L_CVTW(f%d));'%(fd,fs),(),(fd,)
                a,b='f%d'%fs,'f%d'%ft
                E={0:'L_ADD(%s,%s)'%(a,b),1:'L_SUB(%s,%s)'%(a,b),2:'L_MUL(%s,%s)'%(a,b),3:'L_DIVF(%s,%s)'%(a,b),4:'L_SQRT(%s)'%b,5:'L_ABS(%s)'%a,6:a,7:'L_NEG(%s)'%a,0x1c:'L_ADD(acc,L_MUL(%s,%s))'%(a,b),0x1d:'L_SUB(acc,L_MUL(%s,%s))'%(a,b),0x28:'L_MAX(%s,%s)'%(a,b),0x29:'L_MIN(%s,%s)'%(a,b)}
                if f in E:return 'f%d=%s;'%(fd,E[f]),(),(fd,)
                A={0x18:'L_ADD(%s,%s)'%(a,b),0x19:'L_SUB(%s,%s)'%(a,b),0x1a:'L_MUL(%s,%s)'%(a,b),0x1e:'L_ADD(acc,L_MUL(%s,%s))'%(a,b),0x1f:'L_SUB(acc,L_MUL(%s,%s))'%(a,b)}
                if f in A:return 'acc=%s;'%A[f],(),()
                C={0x30:'0',0x32:'%s==%s'%(a,b),0x34:'%s<%s'%(a,b),0x36:'%s<=%s'%(a,b)}
                if f in C:return 'cc=%s;'%C[f],(),()
            raise Skip('cop1 %x.%x'%(fm,f))
        if o==0x1c:
            if f==0x18:s.rd(rs,rt);return '{int64_t m=(int64_t)%s*%s;lo1=(int64_t)(int32_t)m;hi1=(int64_t)(int32_t)(m>>32);}%s'%(lo(rs),lo(rt),s.set(rd,'lo1')),(rd,),()
            if f==0x19:s.rd(rs,rt);return '{uint64_t m=(uint64_t)%s*%s;lo1=(int64_t)(int32_t)m;hi1=(int64_t)(int32_t)(m>>32);}%s'%(u32(rs),u32(rt),s.set(rd,'lo1')),(rd,),()
            if f==0x1a:s.rd(rs,rt);return 'L_DIV(%s,%s,lo1,hi1);'%(lo(rs),lo(rt)),(),()
            if f==0x1b:s.rd(rs,rt);return 'L_DIVU(%s,%s,lo1,hi1);'%(u32(rs),u32(rt)),(),()
            if f==0x10:return s.set(rd,'hi1'),(rd,),()
            if f==0x12:return s.set(rd,'lo1'),(rd,),()
            if f==0x11:s.rd(rs);return 'hi1=%s;'%r(rs),(),()
            if f==0x13:s.rd(rs);return 'lo1=%s;'%r(rs),(),()
            if f==1:s.rd(rs,rt);return '{uint64_t m=(((uint64_t)(uint32_t)hi<<32)|(uint32_t)lo)+(uint64_t)%s*%s;lo=(int64_t)(int32_t)m;hi=(int64_t)(int32_t)(m>>32);}%s'%(u32(rs),u32(rt),s.set(rd,'lo')),(rd,),()
            if f==4 and rd:s.rd(rs);s.used.add(rd);return 'r%d=L_PLZCW(%s);'%(rd,r(rs)),(rd,),()
            hx=lambda n:'HI(%d)'%n if n else '0ull'
            if f==0x29 and sa==0x12 and rd:s.rd(rs,rt);s.used.add(rd);return '{uint64_t h=%s|%s;r%d=%s|%s;HI(%d)=h;}'%(hx(rs),hx(rt),rd,r(rs),r(rt),rd),(rd,),()
            if f==0x09 and sa==0x0e and rd:s.rd(rs,rt);s.used.add(rd);return '{uint64_t h=%s;r%d=%s;HI(%d)=h;}'%(r(rs),rd,r(rt),rd),(rd,),()
            Q={0x08:{0:'PADDW',1:'PSUBW',2:'PCGTW',3:'PMAXW',4:'PADDH',5:'PSUBH',6:'PCGTH',7:'PMAXH',8:'PADDB',9:'PSUBB',0xa:'PCGTB',0x12:'PEXTLW',0x13:'PPACW',0x16:'PEXTLH',0x17:'PPACH',0x1a:'PEXTLB',0x1b:'PPACB',0x1e:'PEXT5',0x1f:'PPAC5'},
               0x28:{2:'PCEQW',3:'PMINW',6:'PCEQH',7:'PMINH',0xa:'PCEQB',0x10:'PADDUW',0x14:'PADDUH',0x18:'PADDUB',0x12:'PEXTUW',0x16:'PEXTUH',0x1a:'PEXTUB'},
               0x09:{0xe:'PCPYLD',0x12:'PAND',0x13:'PXOR',0x1b:'PREVH',0x1e:'PEXEW',0x1f:'PROT3W'},0x29:{0xe:'PCPYUD',0x12:'POR',0x13:'PNOR',0x1b:'PCPYH',0x1e:'PEXCW'}}
            qv=lambda n:'L_Q{%s,HI(%d)}'%(r(n),n) if n else 'L_Q{0,0}'
            if f in Q and sa in Q[f]:
                if not rd:return '',(),()
                s.rd(rs,rt);s.used.add(rd);return '{const L_Q q=L_%s(%s,%s);r%d=q.a;HI(%d)=q.b;}'%(Q[f][sa],qv(rs),qv(rt),rd,rd),(rd,),()
            SH={0x34:'PSLLH',0x36:'PSRLH',0x37:'PSRAH',0x3c:'PSLLW',0x3e:'PSRLW',0x3f:'PSRAW'}
            if f in SH and rd:s.rd(rt);s.used.add(rd);return '{const L_Q q=L_%s(%s,%d);r%d=q.a;HI(%d)=q.b;}'%(SH[f],qv(rt),sa,rd,rd),(rd,),()
            if f==0x30 and sa==0 and rd:s.used.add(rd);return 'r%d=((uint64_t)(uint32_t)hi<<32)|(uint32_t)lo;HI(%d)=((uint64_t)(uint32_t)hi1<<32)|(uint32_t)lo1;'%(rd,rd),(rd,),()
            raise Skip('mmi %02x.%02x'%(f,sa))
        if o in(0x36,0x3e):
            sp,t=ad()
            if o==0x36:
                if rt:s.vw.add(rt)
                return 'v%d=VL%s(%s);'%(rt,sp,t) if rt else '',(),()
            return 'VS%s(%s,%s);'%(sp,t,s.v(rt)),(),()
        if o==0x12:return s.vu(x)
        raise Skip('op %02x %08x'%(o,x))
    def v(s,n):
        if n==0:return 'V0'
        if n not in s.vw:raise Skip('vector input')
        return 'v%d'%n
    def q(s):
        if not s.hasq:raise Skip('Q input')
        return 'VQ()'
    # VU0 macro mode
    def vu(s,x):
        rs=(x>>21)&31;rt=(x>>16)&31;fs=(x>>11)&31;fd=(x>>6)&31;f=x&63
        if not x>>25&1:
            if rs==1 and rt:s.used.add(rt);return 'r%d=VLO(%s);HI(%d)=VHI(%s);'%(rt,s.v(fs),rt,s.v(fs)),(rt,),()
            if rs==5 and fs:s.rd(rt);s.vw.add(fs);return 'v%d=VMK(%s,%s);'%(fs,r(rt),'HI(%d)'%rt if rt else '0ull'),(),()
            if rs==2 and fs==22 and rt:s.hasq=True;return s.s32(rt,'L_F2I(vq)'),(rt,),() # Q used as scratch
            if rs==6 and fs==22:s.rd(rt);s.hasq=True;return 'vq=L_I2F(%s);'%u32(rt),(),()
            if rs==6 and fs==21:s.rd(rt);s.hasi=True;return 'vi=L_I2F(%s);'%u32(rt),(),()
            raise Skip('cop2 move %d'%rs)
        ds=(x>>21)&15;m='M%d'%ds if 0 else str(ds)
        def out(n,e):
            if n==0:return '',(),()
            if ds!=15:
                if n!='acc' and n not in s.vw:e='VSEL(%s,VZ,%s)'%(m,e)
                else:e='VSEL(%s,%s,%s)'%(m,'vacc' if n=='acc' else 'v%d'%n,e)
            if n!='acc':s.vw.add(n)
            else:s.vacc=True
            return '%s=%s;'%('vacc' if n=='acc' else 'v%d'%n,e),(),()
        bc=lambda:'VBC(%s,%d)'%(s.v(rt),x&3)
        if f<0x3c:
            d=fd
            if f<0x1c:op=('ADD','SUB','MADD','MSUB','MAX','MINI','MUL')[f>>2];b=bc()
            elif f in(0x1c,0x20,0x21,0x24,0x25):op={0x1c:'MUL',0x20:'ADD',0x21:'MADD',0x24:'SUB',0x25:'MSUB'}[f];b=s.q()
            elif f in(0x1d,0x1e,0x1f,0x22,0x23,0x26,0x27) and s.hasi:op={0x1d:'MAX',0x1e:'MUL',0x1f:'MINI',0x22:'ADD',0x23:'MADD',0x26:'SUB',0x27:'MSUB'}[f];b='VI()'
            elif 0x28<=f<=0x2f:op=('ADD','MADD','MUL','MAX','SUB','MSUB','OPMSUB','MINI')[f-0x28];b=s.v(rt)
            else:raise Skip('vu %02x'%f)
        else:
            g=((x>>4)&0x7c)|(x&3);d='acc'
            if g<0x10:op=('ADD','SUB','MADD','MSUB')[g>>2];b=bc()
            elif g<0x14:return out(rt,'VITOF(%s,%d)'%(s.v(fs),(0,4,12,15)[g&3]))
            elif g<0x18:return out(rt,'VFTOI(%s,%d)'%(s.v(fs),(0,4,12,15)[g&3]))
            elif g<0x1c:op='MUL';b=bc()
            elif g==0x1d:return out(rt,'VABS(%s)'%s.v(fs))
            elif g in(0x1c,0x20,0x21,0x24,0x25):op={0x1c:'MUL',0x20:'ADD',0x21:'MADD',0x24:'SUB',0x25:'MSUB'}[g];b=s.q()
            elif g in(0x28,0x29,0x2a,0x2c,0x2d):op={0x28:'ADD',0x29:'MADD',0x2a:'MUL',0x2c:'SUB',0x2d:'MSUB'}[g];b=s.v(rt)
            elif g==0x2e:a=s.v(fs);b=s.v(rt);s.vacc=True;return 'vacc=VSEL(14,vacc,VMUL(VYZX(%s),VZXY(%s)));'%(a,b),(),()
            elif g in(0x2f,0x3b):return '',(),()
            elif g==0x30:return out(rt,s.v(fs))
            elif g==0x31:return out(rt,'VMR32(%s)'%s.v(fs))
            elif g in(0x38,0x39,0x3a):
                a='VGET(%s,%d)'%(s.v(fs),(x>>21)&3) if g!=0x39 else '';b='VGET(%s,%d)'%(s.v(rt),(x>>23)&3);s.hasq=True
                return 'vq=%s;'%(('L_VDIV(%s,%s)'%(a,b)) if g==0x38 else 'L_VSQRT(%s)'%b if g==0x39 else 'L_VRSQRT(%s,%s)'%(a,b)),(),()
            else:raise Skip('vu2 %02x'%g)
        a=s.v(fs)
        if op in('MADD','MSUB','OPMSUB') and not s.vacc:raise Skip('ACC input')
        if op=='OPMSUB':return out(d,'VSUB(vacc,VMUL(VYZX(%s),VZXY(%s)))'%(a,b))
        return out(d,{'ADD':'VADD(%s,%s)','SUB':'VSUB(%s,%s)','MUL':'VMUL(%s,%s)','MAX':'VMAX(%s,%s)','MINI':'VMIN(%s,%s)','MADD':'VADD(vacc,VMUL(%s,%s))','MSUB':'VSUB(vacc,VMUL(%s,%s))'}[op]%(a,b))
    def table(s,a,reg):
        try:return s.table_(a,reg,80)
        except Skip:return s.table_(a,reg,480)
    def table_(s,a,reg,win):
        lui={};cnt=None;tab=None
        for q in range(max(s.s,a-win),a,4):
            y=W(q);oo=y>>26;rs=(y>>21)&31;rt=(y>>16)&31;im=y&0xffff
            if oo==15:lui[rt]=im<<16
            elif oo==9 and rs in lui:lui[rt]=(lui[rs]+sx(im))&0xffffffff
            elif oo==11:cnt=im
            elif oo==0 and y&63 in(0x21,0x2d):
                v=lui.get(rs,lui.get(rt))
                if v is not None:lui[(y>>11)&31]=v
            elif oo==0x23 and rs in lui and rt==reg:tab=(lui[rs]+sx(im))&0xffffffff
            if oo==0x23 or oo in(0x20,0x21,0x24,0x25,0x37):lui.pop(rt,None)
            if oo==0 and y&63 not in(0x21,0x2d,8,0x18,0x19):lui.pop((y>>11)&31,None)
        if not(tab and cnt and B<=tab<B+len(RAW)-cnt*4):raise Skip('jump table')
        T=[W(tab+4*i) for i in range(cnt)]
        if not all(s.s<=t<s.e and t%4==0 for t in T):raise Skip('jump table range')
        return T
    # control flow classification: (kind, cond, target, likely)
    def ctl(s,a):
        x=W(a);o=x>>26;rs=(x>>21)&31;rt=(x>>16)&31;t=a+4+sx(x&0xffff)*4
        if o==2:return('j',None,(a&0xf0000000)|((x&0x3ffffff)<<2),0)
        if o==3:return('jal',None,(x&0x3ffffff)<<2,0)
        if o in(4,5,20,21):
            s.rd(rs,rt);c='%s%s%s'%(r(rs),'==' if o in(4,20) else '!=',r(rt))
            if rs==rt:c='1' if o in(4,20) else '0'
            return('b',c,t,o>=20)
        if o in(6,7,22,23):s.rd(rs);return('b','(int64_t)%s%s0'%(r(rs),'<=' if o in(6,22) else '>'),t,o>=20)
        if o==1:
            if rt in(0,1,2,3):s.rd(rs);return('b','(int64_t)%s%s0'%(r(rs),'<' if rt in(0,2) else '>='),t,rt>=2)
            raise Skip('regimm %d'%rt)
        if o==0x11 and rs==8:return('b','cc' if rt&1 else '!cc',t,bool(rt&2))
        if o==0 and x&63==8:return('jr',None,rs,0)
        if o==0 and x&63==9:return('jalr',(x>>11)&31,rs,0)
        if (o==0x10 and x not in(0x42000038,0x42000039)) or (o==0x12 and rs==8):raise Skip('op %02x'%o)
        return None
    def build(s):
        code={};a=s.s;lead={s.s}
        # decode
        while a<s.e:
            c=s.ctl(a)
            if c:
                if a+4>=s.e:raise Skip('slot outside')
                if s.ctl(a+4):raise Skip('branch in slot')
                if c[0]=='jr' and c[2]!=31:
                    try:s.tables[a]=s.table(a,c[2]);lead.update(s.tables[a])
                    except Skip:
                        if c[2]!=25:raise
                        s.tailr.add(a) # virtual tail call
                if c[0]=='b':
                    if not s.s<=c[2]<s.e:raise Skip('branch out')
                    lead.add(c[2])
                if c[0]=='j' and s.s<=c[2]<s.e:lead.add(c[2])
                lead.add(a+8);code[a]=(c,s.ins(a+4));a+=8
            else:code[a]=(None,s.ins(a));a+=4
        # a target that is itself a delay slot gets a separate copy
        extra=[t for t in lead if t<s.e and t not in code]
        for t in extra:
            if s.ctl(t):raise Skip('odd target')
            code[('x',t)]=(None,s.ins(t))
        order=sorted(k for k in code if not isinstance(k,tuple));lead={t for t in lead if t<s.e}
        # dirty registers that must be visible to a callee or caller
        succ={};blk={};cur=None
        for k in order:
            if k in lead or cur is None:cur=k;blk[cur]=[]
            blk[cur].append(k)
            if code[k][0]:cur=None
        def nxt(k):return k+8 if code[k][0] else k+4
        inn={b:(frozenset(),frozenset()) for b in blk};work=[s.s];seen={s.s}
        def go(b,st,rec=None):
            g,f=set(st[0]),set(st[1])
            for k in blk[b]:
                c,(t,w,fw)=code[k];w=set(w)-{0};fw=set(fw)
                if c and c[0]=='b' and c[3]:
                    if rec is not None:rec[k]=(set(g),set(f))
                    return [(c[2],(frozenset(g|w),frozenset(f|fw)))]+([] if c[1]=='1' else [(k+8,(frozenset(g),frozenset(f)))])
                g|=w;f|=fw
                if not c:continue
                if c[0] in('jal','jalr'):
                    g.add(31 if c[0]=='jal' else c[1])
                if rec is not None:rec[k]=(set(g),set(f))
                if c[0] in('jal','jalr'):g=set();f=set();return [(k+8,(frozenset(),frozenset()))]
                if c[0]=='b':return [(c[2],(frozenset(g),frozenset(f)))]+([] if c[1]=='1' else [(k+8,(frozenset(g),frozenset(f)))])
                if c[0]=='jr' and k in s.tables:return [(t,(frozenset(g),frozenset(f))) for t in s.tables[k]]
                if c[0]=='j' and s.s<=c[2]<s.e:return [(c[2],(frozenset(g),frozenset(f)))]
                return []
            l=blk[b][-1];return [(nxt(l),(frozenset(g),frozenset(f)))]
        while work:
            b=work.pop()
            for t,st in go(b,inn[b]):
                if t>=s.e:raise Skip('falls off end')
                if t not in blk: # copied delay slot target: continues after the slot
                    if ('x',t) in code:
                        w=code[('x',t)][1];st=(st[0]|(frozenset(w[1])-{0}),st[1]|frozenset(w[2]));t+=4
                        if t>=s.e:raise Skip('falls off end')
                    else:raise Skip('unmapped target %x'%t)
                n=(inn[t][0]|st[0],inn[t][1]|st[1])
                if n!=inn[t] or t not in seen:inn[t]=n;seen.add(t);work.append(t)
        rec={};blk={b:v for b,v in blk.items() if b in seen};order=[k for b in blk for k in blk[b]];order.sort();extra=[t for t in extra if t+4 in blk]
        for b in blk:go(b,inn[b],rec)
        def flush(k,ret):
            g,f=rec[k];g=g&((SREG|{2,3}) if ret else (SREG|ARGS));f=f&((FS|{0,1}) if ret else (FS|FA))
            if ret:g=g-{31}
            return ''.join('LO(%d)=r%d;'%(x,x) for x in sorted(g))+''.join('FR(%d)=f%d;'%(x,x) for x in sorted(f))
        rel='';  # values a callee returns
        def after():
            return ''.join('r%d=LO(%d);'%(x,x) for x in(2,3) if x in s.used)+''.join('f%d=FR(%d);'%(x,x) for x in(0,1) if x in s.fused)
        o=[]
        def lab(t):return 'L_%x'%t if t in blk else 'X_%x'%t
        for k in order:
            c,(t,w,fw)=code[k]
            if k in blk:o.append('L_%x:;'%k)
            if not c:o.append(t);continue
            kd=c[0]
            if kd=='b':
                if c[3]:o.append('if(%s){%s goto %s;}'%(c[1],t,lab(c[2])))
                elif t:o.append('{int b=%s;%s if(b)goto %s;}'%(c[1],t,lab(c[2])))
                else:o.append('if(%s)goto %s;'%(c[1],lab(c[2])))
            elif kd=='jal':
                s.calls.add(c[2]);s.used.add(31)
                o.append('%s r31=0x%xu;%s CALL(0x%x,0x%x,0x%x);%s'%(t,k+8,'@F%x@'%k,c[2],k,k+8,'@A@'))
            elif kd=='jalr':
                s.rd(c[2]);s.used.add(c[1]);o.append('{uint32_t t=%s;%s r%d=0x%xu;%s CALLR(t,0x%x,0x%x);}%s'%(u32(c[2]),t,c[1],k+8,'@F%x@'%k,k,k+8,'@A@'))
            elif kd=='jr' and k in s.tables:
                T=s.tables[k];o.append('{uint32_t t=%s;%s switch(t){%s default:__builtin_unreachable();}}'%(u32(c[2]),t,''.join('case 0x%xu:goto %s;'%(x,lab(x)) for x in sorted(set(T)))))
            elif kd=='jr' and k in s.tailr:s.rd(25);o.append('{uint32_t t=(uint32_t)r25;%s %s TAILR(t);}'%(t,'@F%x@'%k))
            elif kd=='jr':o.append('{uint32_t t=%s;%s %s RET(t);}'%(u32(31),t,'@R%x@'%k));s.used.add(31)
            elif kd=='j':
                if s.s<=c[2]<s.e:o.append('%s goto %s;'%(t,lab(c[2])))
                else:
                    if c[2] not in START:raise Skip('tail into middle')
                    s.calls.add(c[2]);o.append('%s %s TAIL(0x%x);'%(t,'@F%x@'%k,c[2]))
        for t in extra:
            o.append('X_%x:;%s goto L_%x;'%(t,code[('x',t)][1][0],t+4)) if t+4 in blk else None
            if t+4 not in blk:raise Skip('slot continuation')
        body='\n'.join(x for x in o if x)
        body=re.sub(r'@F([0-9a-f]+)@',lambda m:flush(int(m[1],16),0),body);body=re.sub(r'@R([0-9a-f]+)@',lambda m:flush(int(m[1],16),1),body).replace('@A@',after())
        d='uint64_t '+','.join('r%d=LO(%d)'%(x,x) for x in sorted(s.used))+';' if s.used else ''
        d+='float '+','.join('f%d=FR(%d)'%(x,x) for x in sorted(s.fused))+';' if s.fused else ''
        ex=''
        if re.search(r'\bhi\b|\blo\b',body):ex+='uint64_t hi=0,lo=0;'
        if re.search(r'\bhi1\b|\blo1\b',body):ex+='uint64_t hi1=0,lo1=0;'
        if re.search(r'\bacc\b',body):ex+='float acc=0;'
        if s.vw:ex+='V4F '+','.join('v%d=VZ'%n for n in sorted(s.vw))+';'
        if s.vacc:ex+='V4F vacc=VZ;'
        if s.hasq:ex+='float vq=0;'
        if s.hasi:ex+='float vi=0;'
        if re.search(r'\bcc\b',body):ex+='int cc=0;'
        return 'LEAN(%x)\n{\n%s\n%s\n%s\nLEAN_END\n}\n'%(s.s,d,ex,body)
LIBRARY={int(l,16) for l in open(os.path.join(HERE,'library.txt')) if l.startswith('0x')}
def run(out,only=None):
    os.makedirs(out,exist_ok=True);ok=[];why=collections.Counter();groups={}
    for a,(e,nm) in sorted(START.items()):
        if only and a not in only:continue
        if a in LIBRARY:why['library function handled by the runtime']+=1;continue
        try:c=Fn(a);t=c.build()
        except Skip as x:why[str(x).split(' ')[0]+' '+' '.join(str(x).split(' ')[1:2])]+=1;continue
        ok.append(a);groups.setdefault(a>>15,[]).append(t)
    files=sorted(groups)
    for g in files:open('%s/lean_%02x.cpp'%(out,g),'w').write('#include "lean.h"\n'+''.join(groups[g]))
    open(out+'/lean_table.inc','w').write(''.join('X(%x)\n'%a for a in ok))
    print('translated',len(ok),'functions,',sum(START[a][0]-a for a in ok)//4,'instructions in',len(files),'files');print('left as they are:',sum(why.values()),dict(why.most_common(14)))
if __name__=='__main__':run(sys.argv[2],{int(x,16) for x in sys.argv[3:]} or None)
