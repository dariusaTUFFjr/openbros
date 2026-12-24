#!/usr/bin/env python3
"""Writes about 1,600 short pieces of 32-bit x86 code for `translator_snippets_test`.

  make_snippets.py <clang> <ld.lld> <llvm-objcopy> <output folder>

Every snippet is `t(<marks>, <Intel assembly>, <name>)`. The marks say what may differ from the processor, because
Intel leaves it undefined, and what the registers should hold before:
  A C O P S Z   this flag is undefined afterwards        U   esi and edi need not be aligned
  c             ecx is a small count                     o   esi and edi overlap
  r / m         any rounding mode of the x87 / of SSE    X   x87 with 64 bits of precision instead of 53
  x             the xmm registers are only estimates     !   not run by itself: the inside of another snippet
"""
import re
import struct
import subprocess
import sys

CLANG, LLD, OBJCOPY, OUT = sys.argv[1:5]
T = []


def t(marks, asm, name=None):
    T.append((name or 't%d' % len(T), marks, asm))


R={8:('al','cl','dl','ah','bh'),16:('ax','cx','dx','bx'),32:('eax','ecx','edx','ebx')}
SZ={8:'byte',16:'word',32:'dword'}
for w in(8,16,32):
  a,cx,d=R[w][0],R[w][1],R[w][2]
  for op in 'add adc sub sbb cmp'.split():
    t('',f'{op} {a},{d}'); t('U',f'{op} {SZ[w]} ptr [esi],{cx}'); t('U',f'{op} {a},{SZ[w]} ptr [edi+3]')
    t('',f'{op} {d},-1'); t('',f'{op} {a},0x7f'); t('',f'{op} {a},{a}')
    if op!='cmp': t('',f'lock {op} {SZ[w]} ptr [esi],{cx}')
  for op in 'and or xor test'.split():
    t('A',f'{op} {a},{d}'); t('A',f'{op} {d},{a}'); t('A',f'{op} {SZ[w]} ptr [esi],-2')
    if op!='test': t('A',f'lock {op} {SZ[w]} ptr [esi],{cx}')
  for op in 'inc dec neg'.split():
    t('',f'{op} {d}'); t('',f'{op} {SZ[w]} ptr [esi]'); t('',f'lock {op} {SZ[w]} ptr [esi]')
  t('',f'not {a}'); t('',f'lock not {SZ[w]} ptr [esi]')
  for op in 'shl shr sar'.split():
    ig='AO' if w==32 else 'AOC'
    t(ig,f'{op} {a},cl'); t(ig,f'{op} {SZ[w]} ptr [esi],cl'); t('A',f'{op} {a},1'); t('AO',f'{op} {d},{w-1}'); 
    t('A' if w==32 else 'AC',f'and ecx,-32; {op} {a},cl')
    t('A',f'and ecx,1; {op} {a},cl')
  for op in 'rol ror rcl rcr'.split():
    t('O',f'{op} {a},cl'); t('',f'{op} {d},1'); t('O',f'{op} {d},{w-1}'); t('O',f'{op} {SZ[w]} ptr [esi],cl')
  for op in 'mul imul'.split(): t('ASZP',f'{op} {d}'); t('ASZP',f'{op} {SZ[w]} ptr [esi]')
  for op in 'div idiv'.split(): t('ASZPCO',f'{op} {R[w][1]}'); 
  if w==8: t('ASZPCO','movzx eax,ax; div cl'); t('ASZPCO','movsx eax,al; idiv cl')
  if w==32: t('ASZPCO','cdq; idiv ecx'); t('ASZPCO','xor edx,edx; div ecx'); t('ASZPCO','cdq; idiv dword ptr [esi]')
  if w==16: t('ASZPCO','cwd; idiv cx'); t('ASZPCO','xor edx,edx; div cx')
  if w>8:
    t('ASZP',f'imul {a},{d}'); t('ASZP',f'imul {a},{d},-7'); t('ASZP',f'imul {a},{SZ[w]} ptr [esi],1234')
    for op in('shld','shrd'):
      if w==32: t('AO',f'{op} {a},{d},cl'); 
      else: t('AO',f'and ecx,15; {op} {a},{d},cl')
      t('A',f'{op} {a},{d},1'); t('AO',f'{op} {SZ[w]} ptr [esi],{d},{w-1}'); t('A',f'and ecx,1; {op} {a},{d},cl')
    for op in 'bt bts btr btc'.split():
      t('ASPOZ',f'{op} {a},{d}'); t('ASPO',f'{op} {a},{w-1}'); t('ASPO',f'{op} {SZ[w]} ptr [esi],{w-1}'); t('ASPO',f'and ecx,0x3ff; sub ecx,0x200; {op} {SZ[w]} ptr [esi],{cx}')
      if op!='bt': t('ASPO',f'lock {op} {SZ[w]} ptr [esi],5'); t('ASPO',f'and ecx,0x3ff; sub ecx,0x200; lock {op} {SZ[w]} ptr [esi],{cx}')
    for op in 'bsf bsr'.split(): t('ASPOC',f'{op} {a},{d}'); t('ASPOC',f'{op} {a},{SZ[w]} ptr [esi]')
    t('ASPO',f'tzcnt {a},{d}'); t('ASPO',f'lzcnt {a},{d}'); t('',f'popcnt {a},{d}')
    for cc in 'o no b ae e ne be a s ns p np l ge le g'.split(): t('',f'cmov{cc} {a},{SZ[w]} ptr [esi]'); 
  t('',f'cmpxchg {cx},{d}'); t('',f'cmpxchg {SZ[w]} ptr [esi],{d}'); t('',f'lock cmpxchg {SZ[w]} ptr [esi],{d}')
  aa=a; t('',f'mov {a},{SZ[w]} ptr [esi]; lock cmpxchg {SZ[w]} ptr [esi],{d}')
  t('',f'xadd {cx},{d}'); t('',f'lock xadd {SZ[w]} ptr [esi],{d}'); t('',f'xadd {SZ[w]} ptr [esi],{d}'); t('',f'xchg {a},{d}'); t('',f'xchg {SZ[w]} ptr [esi],{d}')
  s={8:'b',16:'w',32:'d'}[w]
  for df in('','std; '):
    e='; cld'
    for st in('movs','stos','lods','cmps','scas'):
      t('U',f'{df}{st}{s}{e}')
      if st in('movs','stos','lods'): t('Uc',f'{df}rep {st}{s}{e}'); t('co U',f'{df}rep {st}{s}{e}')
      else:
        t('Uc',f'{df}repe {st}{s}{e}'); t('Uc',f'{df}repne {st}{s}{e}'); t('Uco',f'{df}repe {st}{s}{e}')
        t('U',f'mov ecx,0; {df}repe {st}{s}{e}')
for cc in 'o no b ae e ne be a s ns p np l ge le g'.split(): t('',f'set{cc} al'); t('',f'cmp eax,edx; set{cc} bh'); t('',f'cmp al,dl; j{cc} 1f; mov ebx,5; 1: inc ecx')
for x in ['mov ah,cl','mov al,bh','mov ax,cx','mov dh,byte ptr [esi]','movzx eax,ah','movsx eax,bh','movsx eax,cx','movsx ax,cl','movzx cx,dh','xchg ah,al','add ah,bl','bswap eax','cbw','cwde','cwd','cdq','clc','stc','cmc','lahf','pushfd; pop eax; and eax,0x8c5','push 0x8d5; popfd','and eax,0x8d5; push eax; popfd; cld','lea eax,[ecx+edx*4-7]','lea ax,[ecx+edx*8]','lea esp,[esp+4]; sub esp,4',
 'push eax; push -2; push word ptr [esi]; pop cx; pop edx; pop ebx','push esp; pop eax','push eax; pop dword ptr [esp-8]','push eax; push ecx; pop dword ptr [esp]; pop edx','push esi; push dword ptr [esp]; pop eax; pop ecx','pushad; pop eax; pop ecx; add esp,24','pushad; popad','push ebp; mov ebp,esp; sub esp,16; mov [ebp-4],eax; mov ecx,[ebp-4]; leave','push eax; mov esp,esp; pop esp; mov esp,0x220007fc','push 2; pop ecx; 1: dec ecx; jne 1b','mov ecx,5; xor eax,eax; 1: add eax,ecx; loop 1b','mov ecx,5; 1: dec eax; loope 1b','mov ecx,5; 1: dec eax; loopne 1b','jecxz 1f; inc eax; 1: nop',
 'cmpxchg8b qword ptr [esi]','lock cmpxchg8b qword ptr [esi]','mov eax,[esi]; mov edx,[esi+4]; lock cmpxchg8b qword ptr [esi]',
 'sahf','test edx,edx; sbb eax,eax','neg eax; sbb eax,eax; inc eax','cmp eax,edx; adc eax,0','add eax,edx; adc ecx,ebx','sub eax,edx; sbb ecx,ebx','nop']:
  t('A' if x[:4]=='test' or 'and eax,0x8c5' in x else ('AO' if 'shl' in x else ''),x)
t('ASPO','and eax,3; cmp eax,3; ja 9f; jmp dword ptr [eax*4+7f]; .p2align 2; 7: .long 1f,2f,3f,4f; 1: mov ecx,1; ret; 2: mov ecx,2; ret; 3: mov ecx,3; 4: mov edx,4; 9: nop','jt')
t('ASPOCZ','and eax,7; cmp eax,5; ja 9f; movzx eax,byte ptr [eax+8f]; jmp dword ptr [eax*4+7f]; .p2align 2; 7: .long 1f,2f,3f; 8: .byte 0,1,2,2,1,0; 1: mov ecx,1; ret; 2: mov ecx,2; ret; 3: mov ecx,3; 9: nop','jt2')
# x87
X=['fld st(1)','fld st(0)','fld dword ptr [esi]','fld qword ptr [esi]','fld tbyte ptr [esi]; fstp st(0)','fild word ptr [esi]','fild dword ptr [esi]','fild qword ptr [esi]','fildF64','fild qword ptr [esi]; fadd dword ptr [edi]','fst dword ptr [edi]','fstp dword ptr [edi]','fst qword ptr [edi]','fstp qword ptr [edi]','fstp tbyte ptr [edi]','fstp st(1)','fst st(2)','fstp st(0)','fist word ptr [edi]','fist dword ptr [edi]','fistp word ptr [edi]','fistp dword ptr [edi]','fistp qword ptr [edi]','fisttp word ptr [edi]','fisttp dword ptr [edi]','fisttp qword ptr [edi]','fchs','fabs','fsqrt','frndint','fxch st(1)','fxch st(3)','ftst','fldz','fld1','fldpi','fldl2e','fldl2t','fldlg2','fldln2','fcompp','fucompp','fnclex','fninit','fnstcw word ptr [edi]','ffree st(3)','wait; fnstsw ax','fcom st(1); fnstsw ax; and eax,0x4500; test ah,0x44; jnp 1f; inc edx; 1: nop','fnstcw word ptr [edi]; fldcw word ptr [edi]']
for x in X:
  if x=='fildF64': x='mov dword ptr [esi+4],0x40000001; fild qword ptr [esi]; fstp qword ptr [edi]'
  for g in('','X'): 
    if g=='X' and not x.startswith(('fild','fist','fst','frnd','fld tb')): continue
    t('r'+g if x[:3] in('fis','frn') else g,x, )
for op in 'fadd fsub fsubr fmul fdiv fdivr'.split():
  t('',f'{op} st,st(1)'); t('',f'{op} st(2),st'); t('',f'{op}p st(1),st'); t('',f'{op}p st(2),st'); t('',f'{op} dword ptr [esi]'); t('',f'{op} qword ptr [esi]')
  t('',f'fi{op[1:]} dword ptr [esi]'); t('',f'fi{op[1:]} word ptr [esi]')
for op in 'fcom fcomp fucom fucomp'.split():
  t('',f'{op} st(1)'); t('',f'{op} st(3)'); 
  if op[1]=='c': t('',f'{op} dword ptr [esi]'); t('',f'{op} qword ptr [esi]')
t('','ficom dword ptr [esi]'); t('','ficomp word ptr [esi]')
for op in 'fcomi fcomip fucomi fucomip'.split(): t('',f'{op} st,st(1)'); t('',f'{op} st,st(2)')
for cc in 'b e be u nb ne nbe nu'.split(): t('',f'fcmov{cc} st,st(2)')
# sse
for s in('ss','sd','ps','pd'):
  m={'ss':'dword','sd':'qword','ps':'xmmword','pd':'xmmword'}[s]
  for op in 'add sub mul div min max sqrt'.split():
    t('',f'{op}{s} xmm0,xmm1'); t('',f'{op}{s} xmm2,{m} ptr [esi]'); t('',f'{op}{s} xmm1,xmm1')
  for i in range(8): t('',f'cmp{s} xmm0,xmm1,{i}'); t('',f'cmp{s} xmm0,{m} ptr [esi],{i}')
  for i in(0,1,2,3,4,8,9,10,11,12): t('m',f'round{s} xmm0,xmm1,{i}')
for x in('ss','sd'):
  for o in('comi','ucomi'): t('',f'{o}{x} xmm0,xmm1'); t('',f'{o}{x} xmm0,xmm0'); t('',f'{o}{x} xmm0,{"dword" if x=="ss" else "qword"} ptr [esi]'); t('',f'{o}{x} xmm0,xmm1; lahf; test ah,0x44; jnp 1f; inc edx; 1: jbe 2f; inc ecx; 2: nop')
  t('m',f'cvtsi2{x} xmm0,eax'); t('',f'cvtsi2{x} xmm1,dword ptr [esi]'); 
  for tt in('','t'): t('m',f'cvt{tt}{x}2si eax,xmm0'); t('m',f'cvt{tt}{x}2si ecx,{"dword" if x=="ss" else "qword"} ptr [esi]')
for o in 'cvtss2sd cvtsd2ss cvtps2pd cvtpd2ps cvtdq2pd cvtdq2ps cvtps2dq cvttps2dq cvtpd2dq cvttpd2dq'.split():
  t('' if o in('cvtsd2ss','cvtpd2ps') else 'm',f'{o} xmm0,xmm1')
  m='qword' if o in('cvtps2pd','cvtdq2pd','cvtsd2ss') else 'dword' if o=='cvtss2sd' else 'xmmword'; t('',f'{o} xmm0,{m} ptr [esi]')
P='paddb paddw paddd paddq psubb psubw psubd psubq paddsb paddsw paddusb paddusw psubsb psubsw psubusb psubusw pmullw pmulld pmulhw pmulhuw pmuludq pmaddwd pmulhrsw pcmpeqb pcmpeqw pcmpeqd pcmpeqq pcmpgtb pcmpgtw pcmpgtd pminub pmaxub pminsb pmaxsb pminuw pmaxuw pminsw pmaxsw pminud pmaxud pminsd pmaxsd psllw pslld psllq psrlw psrld psrlq psraw psrad pshufb punpcklbw punpckhbw punpcklwd punpckhwd punpckldq punpckhdq punpcklqdq punpckhqdq packsswb packuswb packssdw packusdw pabsb pabsw pabsd psignb psignw psignd phaddw phaddd phaddsw phsubw phsubd phsubsw ptest pavgb pavgw psadbw pand pandn por pxor andps andnps orps xorps andpd andnpd orpd xorpd unpcklps unpckhps unpcklpd unpckhpd haddps hsubps haddpd hsubpd addsubps addsubpd movsldup movshdup movaps movups movdqa movdqu'.split()
for o in P:
  t('',f'{o} xmm0,xmm1'); t('',f'{o} xmm1,xmmword ptr [esi]'); t('',f'{o} xmm2,xmm2')
for o,n in dict(w=16,d=32,q=64).items():
  for k in 'psll psrl psra'.split():
    if k+o=='psraq': continue
    for i in(0,1,n-1,n,255): t('',f'{k}{o} xmm0,{i}')
    t('A',f'and ecx,63; movd xmm1,ecx; {k}{o} xmm0,xmm1')
for i in(0,1,8,15,16,200): t('',f'pslldq xmm0,{i}'); t('',f'psrldq xmm0,{i}')
for i in(0,0x1b,0xe4,0x93,0xff,0x4e):
  for o in 'pshufd pshuflw pshufhw shufps shufpd dppd insertps pblendw blendps blendpd'.split():
    t('',f'{o} xmm0,xmm1,{i & (3 if o in("shufpd","blendpd") else 15 if o=="blendps" else 255)}')
for i in(0,1,5,15,16,20,31,32): t('',f'palignr xmm0,xmm1,{i}')
for x in ['movss xmm0,xmm1','movss xmm0,dword ptr [esi]','movss dword ptr [edi],xmm1','movsd xmm0,xmm1','movsd xmm0,qword ptr [esi]','movsd qword ptr [edi],xmm1','movd xmm0,eax','movd eax,xmm0','movd xmm0,dword ptr [esi]','movd dword ptr [edi],xmm0','movq xmm0,xmm1','movq xmm0,qword ptr [esi]','movq qword ptr [edi],xmm0','movlps xmm0,qword ptr [esi]','movhps xmm0,qword ptr [esi]','movlps qword ptr [edi],xmm0','movhps qword ptr [edi],xmm0','movlpd xmm0,qword ptr [esi]','movhpd xmm0,qword ptr [esi]','movhlps xmm0,xmm1','movlhps xmm0,xmm1','movmskps eax,xmm0','movmskpd eax,xmm0','pmovmskb eax,xmm0','movddup xmm0,xmm1','movups xmmword ptr [edi],xmm0','movaps xmmword ptr [edi],xmm0','movntdq xmmword ptr [edi],xmm0','movnti dword ptr [edi],eax','stmxcsr dword ptr [edi]','pextrw eax,xmm0,5','pextrw eax,xmm0,13','pextrb eax,xmm0,9','pextrd eax,xmm0,3','pinsrw xmm0,eax,6','pinsrw xmm0,word ptr [esi],2','pinsrb xmm0,eax,9','pinsrd xmm0,eax,2','pinsrb xmm0,byte ptr [esi],1','extractps eax,xmm0,2','insertps xmm0,dword ptr [esi],0x9c','blendvps xmm1,xmm2,xmm0','blendvpd xmm1,xmm2,xmm0','pblendvb xmm1,xmm2,xmm0','lddqu xmm0,xmmword ptr [esi]','movntps xmmword ptr [edi],xmm0','std; mov ecx,1; cld']+[f'pmov{a}x{b} xmm0,xmm1' for a in'sz' for b in'bw bd bq wd wq dq'.split()]: t('',x)
t('','mulss xmm0,xmm1; addss xmm0,xmm2; mulsd xmm3,xmm4; subsd xmm3,xmm5','fma'); t('','fmul st,st(1); fadd st,st(2)','fma87')
for x in ['rcpss xmm0,xmm1','rsqrtss xmm0,xmm1','rcpps xmm0,xmm1','rsqrtps xmm0,xmm1']: t('x',x)

# functions entered in the middle, and ways back out
t('A','push ebx; mov ebx,eax; mov eax,offset MA; jmp eax; ENT MA: add ebx,3; mov ecx,ebx; pop ebx','mid_jmp')
t('A','push ebp; mov ebp,esp; push ebx; .byte 0x68; .long MB; ret; nop; ENT MB: inc eax; pop ebx; leave','mid_pushret')
t('A','call MC; ENT MC: pop eax; add eax,2','callpop')
t('ASPOCZ','and eax,3; neg eax; jmp dword ptr [eax*4+MT+12]; .p2align 2; MT: .long N1,N2,N3,N4; ENT N1: mov ecx,1; ret; ENT N2: mov ecx,2; ret; ENT N3: mov ecx,3; ENT N4: mov edx,4','jtneg2')
t('ASPOCZ','push ebx; push esi; and eax,1; cmp edx,ecx; mov edx,offset O1; jb 1f; mov edx,offset O2; 1: jmp edx; ENT O1: mov ecx,1; pop esi; pop ebx; ret; ENT O2: pop esi; pop ebx; mov ecx,7','mid_two')
t('A','call FF; add eax,1; ret; .p2align 4; ENT FF: mov ecx,offset GG; add esp,0; jmp ecx; ENT GG: add eax,edx; ret 0','tail')
t('A','push 5; push 6; call HH; add eax,1; jmp 9f; .p2align 4; ENT HH: mov eax,[esp+4]; imul eax,[esp+8]; ret 8; 9: nop','stdcall')
t('A','cmp eax,edx; pushfd; popfd; setl cl; setb ch; setp dl','flagsave')
t('U','push edi; mov ecx,5; rep movsd; pop edi','copy20')
t('U','lea edi,[esi+1]; mov ecx,64; rep movsb','patfill1'); t('U','lea edi,[esi+4]; mov ecx,33; rep movsd','patfill4')
t('U','lea edi,[esi+30]; std; lea esi,[edi-3]; mov ecx,20; rep movsb; cld','patback'); t('U','lea edi,[esi+2]; mov ecx,33; cld; rep movsd','patfill2o'); t('UA','mov ecx,40; or eax,-1; rep stosd','fillconst'); t('U','xor eax,eax; mov ecx,-1; repne scasb; not ecx; dec ecx','strlen')
t('U','mov ecx,31; 1: mov al,[esi]; mov [esi+3],al; inc esi; dec ecx; jnz 1b','loopcopy')
t('ASPOC','mov eax,0x80000000; or ecx,-1; cdq; idiv ecx','ovf')
t('ASPOCZ','imul eax,edx; mov ecx,eax; mov eax,0x66666667; imul ecx; sar edx,2; mov eax,edx; shr eax,31; add eax,edx','div10')
t('ASPOCZ','mul edx; add eax,ecx; adc edx,ebx; shrd eax,edx,7; shr edx,7','u64')
# UA changes neither ebx nor xmm3 and leaves them alone, UB changes both, the caller only reads them.
t('A','call UA; movups xmmword ptr [edi],xmm3; mov dword ptr [edi+16],ebx; jmp 9f; .p2align 4; ENT UA: test eax,eax; js 1f; call UB; 1: movaps xmm4,xmm3; ret; .p2align 4; ENT UB: paddd xmm3,xmm1; lea ebx,[ebx+ecx]; ret; 9: nop','unchanged')
t('ASPO','movmskps eax,xmm0; cvttss2si ecx,xmm1; test ecx,ecx; sete dl','misc1')
t('A','sub eax,edx; cmovs eax,ecx; cmp eax,ebx; cmovg eax,ebx','clamp')
t('A','stmxcsr dword ptr [edi]; and dword ptr [edi],-0x6041; or dword ptr [edi],0x4000; ldmxcsr dword ptr [edi]; cvtss2si eax,xmm0; cvtsi2ss xmm1,ecx','rounding')
t('','movss xmm0,dword ptr [esi]; mulss xmm0,dword ptr [esi+4]; addss xmm0,dword ptr [esi+8]; divss xmm0,xmm1; movss dword ptr [edi],xmm0; fld dword ptr [edi]; fstp dword ptr [edi+4]','ps_x87')
t('','movd xmm0,eax; cvtdq2ps xmm0,xmm0; movd xmm1,edx; cvtdq2pd xmm1,xmm1; cvtpd2ps xmm1,xmm1; comiss xmm0,xmm1','itof')


E=[]
def fx(z):
  z=z.strip(); m=re.match(r'ENT (\w+):',z)
  if m: E.append(m[1]); z=z[4:]
  return z
o=['.intel_syntax noprefix','.text','start:']
for i,(n,g,a) in enumerate(T):
  o+=['.p2align 4,0xcc',f'T{i}:']+[fx(z) for z in a.split(';')]+['ret']
o+=['.fill 32,1,0xcc','.section .tab,"a"']+[f'.long T{i}' for i in range(len(T))]+[f'.long {e}' for e in E]
T+=[(e,'!','extra') for e in E]
open(f'{OUT}/snippets.s', 'w').write('\n'.join(o) + '\n')
for command in (
    [CLANG, '--target=i686-linux-gnu', '-c', f'{OUT}/snippets.s', '-o', f'{OUT}/snippets.o'],
    [LLD, '-m', 'elf_i386', '--section-start=.text=0x20000000', '--section-start=.tab=0x30000000', '-e', '0x20000000',
     f'{OUT}/snippets.o', '-o', f'{OUT}/snippets.elf'],
    [OBJCOPY, '-O', 'binary', '-j', '.text', f'{OUT}/snippets.elf', f'{OUT}/snippets.bin'],
    [OBJCOPY, '-O', 'binary', '-j', '.tab', f'{OUT}/snippets.elf', f'{OUT}/snippets.tab'],
):
    subprocess.check_call(command)
table = open(f'{OUT}/snippets.tab', 'rb').read()
with open(f'{OUT}/snippets.txt', 'w') as f:
    for i, (name, marks, asm) in enumerate(T):
        f.write('%x|%s|%s|%s\n' % (struct.unpack_from('<I', table, 4 * i)[0] - 0x20000000, name, marks, asm))
