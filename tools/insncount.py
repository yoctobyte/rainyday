#!/usr/bin/env python3
"""tools/insncount.py KERNEL.elf g|r|p [BUSYBOX]: the kernel instructions of one system call, by function.

A program calls getppid (g), reads 80 bytes of /dev/zero (r) or polls it (p) without end in QEMU
(TCG, one instruction a block, the clock tied to the instruction count so that ticks are rare);
the log of what ran is cut at each return to user space, and the median call's instructions are
summed by the nearest symbol before them (pxx's static functions have none: theirs count for the
global function before). Counts, not times; to compare two builds or two versions (ticket 0158)."""
import shutil,tempfile,subprocess,sys,socket,time,os,bisect,collections,re
LOOP=r'''#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/syscall.h>
int main(int c,char**v){int m=c>1?v[1][0]:'g';int z=open("/dev/zero",O_RDONLY);char b[80];struct pollfd p={z,POLLIN,0};printf("LOOP-READY\n");fflush(stdout);
for(;;){if(m=='g')syscall(SYS_getppid);else if(m=='r')read(z,b,80);else poll(&p,1,0);}}
'''
elf,mode=sys.argv[1],sys.argv[2]; bb=sys.argv[3] if len(sys.argv)>3 else '/usr/bin/busybox'; R=os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
W=tempfile.mkdtemp(prefix='rainyday-ic.'); t=W+'/w'
open(W+'/loop.c','w').write(LOOP); subprocess.run(['gcc','-O2','-w','-static','-o',W+'/loop',W+'/loop.c'],check=True)
open(t+'.sh','w').write('#!/bin/ash\nmkdir -p /dev; exec /bin/loop %s > /dev/console 2>&1\n'%mode); os.chmod(t+'.sh',0o755)
subprocess.run([R+'/tools/mkroot-busybox.sh',t+'.cpio',bb,t+'.sh','bin/loop='+W+'/loop'],check=True,stdout=subprocess.DEVNULL)
q=subprocess.Popen(['nice','-n','15','qemu-system-x86_64','-accel','tcg,one-insn-per-tb=on','-icount','shift=0','-cpu','max','-m','512','-smp','1','-kernel',elf,'-initrd',t+'.cpio','-append',' ','-display','none','-serial','file:'+t+'.con','-monitor','unix:'+t+'.mon,server,nowait','-no-reboot'],stdin=subprocess.DEVNULL)
try:
    for _ in range(1000):
        if os.path.exists(t+'.con') and b'LOOP-READY' in open(t+'.con','rb').read(): break
        time.sleep(.1)
    else: sys.exit('no loop: '+open(t+'.con','rb').read()[-500:].decode(errors='replace'))
    time.sleep(1)
    s=socket.socket(socket.AF_UNIX); s.connect(t+'.mon'); s.recv(4096)
    for c in ('logfile %s.log'%t,'log exec,nochain'): s.sendall((c+'\n').encode()); time.sleep(.05)
    time.sleep(2.5); s.sendall(b'log none\n'); time.sleep(.5)
finally: q.kill()
syms=sorted((int(a,16),n) for a,k,n in (l.split()[-3:] for l in subprocess.run(['nm',elf],capture_output=True,text=True).stdout.splitlines() if len(l.split())==3) if k in 'tT')
A=[a for a,_ in syms]; cnt=collections.Counter(); calls=0; tot=0; user=0
cur=collections.Counter(); good=[]
for l in open(t+'.log',errors='replace'):
    m=re.search(r'\[[0-9a-f]+/([0-9a-f]+)/',l)
    if not m: continue
    a=int(m.group(1),16)
    if a<1<<47:
        if cur: good.append(cur); cur=collections.Counter()
        continue
    i=bisect.bisect_right(A,a)-1; cur[syms[i][1]]+=1
good=good[1:]; good.sort(key=lambda c:sum(c.values())); med=good[len(good)//2]
print(os.path.basename(os.path.dirname(elf)),mode,'calls',len(good),'kernel instructions in a median call',sum(med.values()))
for n,c in med.most_common(24): print('  %5d %s'%(c,n))
shutil.rmtree(W)
