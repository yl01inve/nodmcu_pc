#!/usr/bin/env python3
"""Assemble the MINX bytecode programs (UNIX_VM.md) into vmprogs.h, and validate
them with a reference Python VM before they ship.

Image file layout:
  [0]=0xE1 [1]=ver [2..3]=codelen(LE16) [4..5]=datalen(LE16)
  [6..]=code (codelen) [..]=init data (datalen)
exec: code->codemem (PC=0), initdata->datamem[0..datalen), datamem zeroed above.

Data memory is 256 bytes (8-bit addresses): constants (from initdata) in [0,16),
locals in [16,64), read/name buffer [64,192), argv buffer [192,256).

Usage: python3 asm_progs.py   -> self-tests, writes vmprogs.h
"""
import os

OPS = {
 "HALT":(0x00,0),"PUSHB":(0x01,1),"DROP":(0x02,0),"DUP":(0x03,0),"SWAP":(0x04,0),
 "OVER":(0x05,0),"ADD":(0x06,0),"SUB":(0x07,0),"LT":(0x08,0),"EQ":(0x09,0),
 "LOAD":(0x0A,0),"STORE":(0x0B,0),"JMP":(0x0C,2),"JZ":(0x0D,2),"JNZ":(0x0E,2),
 "SYS":(0x0F,1),"LDL":(0x10,1),"STL":(0x11,1),
}
SYS = {"exit":0,"write":1,"read":2,"open":3,"close":4,"argc":5,"argv":6,"getdents":7,"getpid":8,
       "stat":9,"chdir":10,"getppid":11,"getcwd":12,"fstat":13,"access":14,"errno":15,
       "kill":16,"signal":17,"sigreturn":18,"getpgrp":19,"setpgid":20,
       "fork":21,"exec":22,"wait":23,"pipe":24,"dup":25,"dup2":26,"lseek":27,
       "unlink":28,"mkdir":29,"rmdir":30,"link":31,"chmod":32,
       "seteuid":33,"geteuid":34,"getuid":35}

RD=64; ARG=192; Lc,L1,L2,L3,L4 = 16,17,18,19,20   # locals

class A:
    def __init__(self): self.it=[]
    def l(self,n): self.it.append(('.lbl',n)); return self
    def e(self,m,o=0): self.it.append((m,o)); return self
    def j(self,m,lab): self.it.append((m,('@',lab))); return self
    def d(self,m,lab): self.it.append((m,('#',lab))); return self   # data addr per operand
    def sys(self,n): return self.e("SYS",SYS[n])
    def asm(self, data_labels):
        pl=0; labels={}; code=[]
        for t in self.it:
            if t[0]=='.lbl': labels[t[1]]=pl
            else:
                n=OPS[t[0]][1]; code.append((t[0],t[1],pl)); pl+=1+n
        # data addresses
        daddr={}; dof=0
        data=bytearray()
        for name,b in data_labels.items():
            daddr[name]=dof; data+=b; dof+=len(b)
        out=bytearray(); fix=[]
        for m,oper,at in code:
            op,n=OPS[m]; out.append(op)
            if n==0: continue
            if n==1:
                if isinstance(oper,tuple) and oper[0]=='#': out.append(daddr[oper[1]])
                else: out.append(oper & 0xFF)
            else:  # jump rel16 from after operand
                after=len(out)+2; out+=b"\0\0"
                fix.append((len(out)-2, labels[oper[1]]-after))
        for pos,rel in fix:
            out[pos]=rel&0xFF; out[pos+1]=(rel>>8)&0xFF
        hdr=bytes([0xE1,0x00,len(out)&0xFF,(len(out)>>8)&0xFF,len(data)&0xFF,(len(data)>>8)&0xFF])
        return hdr+bytes(out)+bytes(data)

def p_echo():
    a=A(); a.sys("argc"); a.e("STL",Lc); a.e("PUSHB",1); a.e("STL",L1)
    a.l("LOOP"); a.e("LDL",L1); a.e("LDL",Lc); a.e("LT"); a.j("JZ","END")
    a.e("LDL",L1); a.e("PUSHB",2); a.e("LT"); a.j("JNZ","NOSP")
    a.e("PUSHB",1); a.d("PUSHB","SPACE"); a.e("PUSHB",1); a.sys("write"); a.e("DROP")
    a.l("NOSP"); a.e("LDL",L1); a.e("PUSHB",ARG); a.sys("argv"); a.e("STL",L2)
    a.e("PUSHB",1); a.e("PUSHB",ARG); a.e("LDL",L2); a.sys("write"); a.e("DROP")
    a.e("LDL",L1); a.e("PUSHB",1); a.e("ADD"); a.e("STL",L1); a.j("JMP","LOOP")
    a.l("END"); a.e("PUSHB",1); a.d("PUSHB","NL"); a.e("PUSHB",1); a.sys("write"); a.e("DROP")
    a.e("HALT"); return a, {"SPACE":b" ","NL":b"\n"}

def p_cat():
    a=A(); a.sys("argc"); a.e("STL",Lc)
    a.e("LDL",Lc); a.e("PUSHB",2); a.e("LT"); a.j("JNZ","STDIN")
    a.e("PUSHB",1); a.e("PUSHB",ARG); a.sys("argv"); a.e("DROP")
    a.e("PUSHB",ARG); a.e("PUSHB",0); a.sys("open")
    a.e("DUP"); a.e("PUSHB",0); a.e("LT"); a.j("JZ","HAVEFD")   # open failed => exit(1)
    a.e("PUSHB",1); a.sys("exit")
    a.l("STDIN"); a.e("PUSHB",0)
    a.l("HAVEFD"); a.e("STL",L3); a.l("RL")
    a.e("LDL",L3); a.e("PUSHB",RD); a.e("PUSHB",128); a.sys("read"); a.e("STL",L4)
    a.e("LDL",L4); a.j("JZ","RD")
    a.e("PUSHB",1); a.e("PUSHB",RD); a.e("LDL",L4); a.sys("write"); a.e("DROP")
    a.j("JMP","RL")
    a.l("RD"); a.e("HALT"); return a, {"NL":b"\n"}

def p_ls():
    a=A()
    a.sys("argc"); a.e("PUSHB",2); a.e("LT"); a.j("JNZ","GO")    # if argc<2 list cwd
    a.e("PUSHB",1); a.e("PUSHB",ARG); a.sys("argv"); a.e("DROP")  # argv(1,ARG)
    a.e("PUSHB",ARG); a.sys("chdir")
    a.e("DUP"); a.e("PUSHB",0); a.e("LT"); a.j("JZ","GO")         # chdir failed => exit(1)
    a.e("PUSHB",1); a.sys("exit")
    a.l("GO")
    a.e("PUSHB",0); a.e("STL",L1); a.l("LOOP")
    a.e("LDL",L1); a.e("PUSHB",RD); a.sys("getdents"); a.e("STL",L2)
    a.e("LDL",L2); a.j("JZ","DONE")
    a.e("PUSHB",1); a.e("PUSHB",RD); a.e("LDL",L2); a.sys("write"); a.e("DROP")
    a.e("PUSHB",1); a.d("PUSHB","NL"); a.e("PUSHB",1); a.sys("write"); a.e("DROP")
    a.e("LDL",L1); a.e("PUSHB",1); a.e("ADD"); a.e("STL",L1); a.j("JMP","LOOP")
    a.l("DONE"); a.e("HALT"); return a, {"NL":b"\n"}

def p_pwd():
    a=A(); a.e("PUSHB",RD); a.sys("getcwd"); a.e("STL",L4)
    a.e("PUSHB",1); a.e("PUSHB",RD); a.e("LDL",L4); a.sys("write"); a.e("DROP")
    a.e("PUSHB",1); a.d("PUSHB","NL"); a.e("PUSHB",1); a.sys("write"); a.e("DROP")
    a.e("HALT"); return a, {"NL":b"\n"}

PROGS={"echo":p_echo(),"cat":p_cat(),"ls":p_ls(),"pwd":p_pwd()}

# ---------------- reference VM ----------------
def s16(v): return v-65536 if v>32767 else v
def runvm(img, argv, files, ents, stdin=b"", statdb=None):
    clen=img[2]|(img[3]<<8); dlen=img[4]|(img[5]<<8)
    code=bytearray(img[6:6+clen]); data=bytearray(256); data[:dlen]=img[6+clen:6+clen+dlen]
    st=[]; pc=0; out=bytearray(); inp=bytearray(stdin); ip=0; n=0; err=0
    while True:
        n+=1
        if n>500000: raise SystemExit("vm loop")
        op=code[pc]; pc+=1
        if op==0x00: break
        elif op==0x01: st.append(code[pc]); pc+=1
        elif op==0x02: st.pop()
        elif op==0x03: st.append(st[-1])
        elif op==0x04: st[-1],st[-2]=st[-2],st[-1]
        elif op==0x05: st.append(st[-2])
        elif op==0x06: b=st.pop(); a=st.pop(); st.append(a+b)
        elif op==0x07: b=st.pop(); a=st.pop(); st.append(a-b)
        elif op==0x08: b=st.pop(); a=st.pop(); st.append(1 if a<b else 0)
        elif op==0x09: b=st.pop(); a=st.pop(); st.append(1 if a==b else 0)
        elif op==0x0A: st.append(data[st.pop()])
        elif op==0x0B: ad=st.pop(); data[ad]=st.pop()&0xFF
        elif op==0x0C: r=s16(code[pc]|(code[pc+1]<<8)); pc+=2; pc+=r
        elif op==0x0D: r=s16(code[pc]|(code[pc+1]<<8)); pc+=2; v=st.pop(); pc+= r if v==0 else 0
        elif op==0x0E: r=s16(code[pc]|(code[pc+1]<<8)); pc+=2; v=st.pop(); pc+= r if v!=0 else 0
        elif op==0x0F:
            s=code[pc]; pc+=1
            if s==0: break
            elif s==1: ln=st.pop(); ad=st.pop(); st.pop(); out+=bytes(data[ad:ad+ln]); st.append(ln)
            elif s==2: ln=st.pop(); ad=st.pop(); st.pop(); t=inp[ip:ip+ln]; ip+=len(t); data[ad:ad+len(t)]=t; st.append(len(t))
            elif s==3: st.pop(); ad=st.pop(); p=bytes(data[ad:ad+32]).split(b"\0")[0]; ok=3 if p in files else -1; err=0 if ok==3 else 2; st.append(ok)
            elif s==4: st.pop(); st.append(0)
            elif s==5: st.append(len(argv))
            elif s==6: dst=st.pop(); i=st.pop(); b=argv[i].encode(); data[dst:dst+len(b)]=b; st.append(len(b))
            elif s==7:
                dst=st.pop(); i=st.pop()
                if i<len(ents): b=ents[i].encode(); data[dst:dst+len(b)]=b; st.append(len(b))
                else: st.append(0)
            elif s==8: st.append(1)
            elif s==9:
                dst=st.pop(); ad=st.pop(); name=bytes(data[ad:ad+32]).split(b"\0")[0].decode()
                if statdb and name in statdb:
                    for k,v in enumerate(statdb[name]):
                        data[dst+2*k]=v&0xFF; data[dst+2*k+1]=(v>>8)&0xFF
                    st.append(0)
                else: st.append(-1)
            elif s==10: st.pop(); st.append(0)          # chdir
            elif s==11: st.append(1)                    # getppid
            elif s==12: dst=st.pop(); data[dst:dst+1]=b"/"; st.append(1)  # getcwd -> "/"
            elif s==13: dst=st.pop(); st.pop(); st.append(-1)             # fstat (no ofile table here)
            elif s==14: st.pop(); st.pop(); st.append(0)                  # access: allow
            elif s==15: st.append(err)                                   # errno
            elif s==16: st.pop(); st.pop(); st.append(0)                 # kill (no signal model here)
            elif s==17: st.pop(); st.pop(); st.append(0)                 # signal (no handler model here)
            elif s==18: pass                                             # sigreturn
            elif s==19: st.append(1)                                     # getpgrp
            elif s==20: st.pop(); st.pop(); st.append(0)                 # setpgid
            elif s==21: st.append(1)                                     # fork (no multi-proc model here)
            elif s==22: st.pop(); st.append(-1); err=8                   # exec (unsupported here)
            elif s==23: st.pop(); st.pop(); st.append(-1); err=10        # wait (no children here)
            elif s==24: st.pop(); st.append(-1); err=24                  # pipe (EMFILE)
            elif s==25: st.pop(); st.append(-1); err=9                   # dup (EBADF)
            elif s==26: st.pop(); st.pop(); st.append(-1); err=9         # dup2
            elif s==27: st.pop(); st.pop(); st.pop(); st.append(-1); err=29  # lseek (ESPIPE)
            elif s==28: st.pop(); st.append(0)                           # unlink
            elif s==29: st.pop(); st.append(0)                           # mkdir
            elif s==30: st.pop(); st.append(0)                           # rmdir
            elif s==31: st.pop(); st.pop(); st.append(0)                 # link
            elif s==32: st.pop(); st.pop(); st.append(0)                 # chmod
            elif s==33: st.pop(); st.append(-1); err=1                   # seteuid (EPERM here)
            elif s==34: st.append(0)                                     # geteuid (uid 0)
            elif s==35: st.append(0)                                     # getuid (uid 0)
            else: raise SystemExit("bad sys")
        elif op==0x10: st.append(data[code[pc]]); pc+=1
        elif op==0x11: v=st.pop(); data[code[pc]]=v&0xFF; pc+=1
        else: raise SystemExit("bad op %02x"%op)
    return bytes(out)

def emit(imgs):
    L=["/* generated by asm_progs.py - do not edit */","#ifndef VMPROGS_H","#define VMPROGS_H"]
    for k,b in imgs.items():
        L.append("static const unsigned char PROG_%s[]={%s};"%(k,",".join(str(x) for x in b)))
        L.append("#define PROG_%s_LEN %d"%(k,len(b)))
    L+=["#endif",""]
    return "\n".join(L)

if __name__=="__main__":
    imgs={}
    for k,(a,d) in PROGS.items():
        img=a.asm(d); imgs[k]=img
        print("%-5s %3d bytes code+data  %s"%(k,len(img),img.hex()))
    assert runvm(imgs["echo"],["echo","hello","world"],{},[])==b"hello world\n"
    assert runvm(imgs["cat"],["cat"],{"readme":b""},[],stdin=b"abc\ndef\n")==b"abc\ndef\n"
    assert runvm(imgs["cat"],["cat","missing"],{},[],stdin=b"")==b""     # open failure => exit(1), no output
    assert runvm(imgs["ls"],["ls"],{},["readme","motd","passwd"])==b"readme\nmotd\npasswd\n"
    assert runvm(imgs["pwd"],["pwd"],{},[],statdb={})==b"/\n"
    # stat(2): mode of a 0644 file is written little-endian into the data buffer
    t=A(); t.d("PUSHB","NAME"); t.e("PUSHB",RD); t.sys("stat"); t.e("DROP")
    t.e("PUSHB",1); t.e("PUSHB",RD); t.e("PUSHB",2); t.sys("write"); t.e("DROP"); t.e("HALT")
    out=runvm(t.asm({"NAME":b"readme"}),["t"],{},[],statdb={"readme":(0o100644,5,0,0,0,1)})
    assert out==bytes([0o100644&0xFF,(0o100644>>8)&0xFF]), out
    # chdir(2) returns 0
    c=A(); c.d("PUSHB","D"); c.sys("chdir"); c.e("STL",RD+1)
    c.e("PUSHB",1); c.e("PUSHB",RD+1); c.e("PUSHB",1); c.sys("write"); c.e("DROP"); c.e("HALT")
    assert runvm(c.asm({"D":b"/bin"}),["t"],{},[],statdb={})==b"\x00"
    # getppid(2) returns 1 here
    g=A(); g.sys("getppid"); g.e("STL",RD+1)
    g.e("PUSHB",1); g.e("PUSHB",RD+1); g.e("PUSHB",1); g.sys("write"); g.e("DROP"); g.e("HALT")
    assert runvm(g.asm({}),["t"],{},[],statdb={})==b"\x01"
    # errno(15): failed open sets ENOENT (2)
    er=A(); er.d("PUSHB","NAME"); er.e("PUSHB",0); er.sys("open"); er.e("DROP"); er.sys("errno"); er.e("STL",RD+1)
    er.e("PUSHB",1); er.e("PUSHB",RD+1); er.e("PUSHB",1); er.sys("write"); er.e("DROP"); er.e("HALT")
    assert runvm(er.asm({"NAME":b"missing"}),["t"],{},[],statdb={})==b"\x02"
    # getpgrp(19) returns the process group id (1 in the reference VM)
    gp=A(); gp.sys("getpgrp"); gp.e("STL",RD+1)
    gp.e("PUSHB",1); gp.e("PUSHB",RD+1); gp.e("PUSHB",1); gp.sys("write"); gp.e("DROP"); gp.e("HALT")
    assert runvm(gp.asm({}),["t"],{},[],statdb={})==b"\x01"
    # geteuid(34)/getuid(35): 0 in the single-user reference VM
    gu=A(); gu.sys("geteuid"); gu.sys("getuid"); gu.e("ADD"); gu.e("STL",RD+1)
    gu.e("PUSHB",1); gu.e("PUSHB",RD+1); gu.e("PUSHB",1); gu.sys("write"); gu.e("DROP"); gu.e("HALT")
    assert runvm(gu.asm({}),["t"],{},[],statdb={})==b"\x00"
    print("self-test OK")
    open(os.path.join(os.path.dirname(os.path.abspath(__file__)),"vmprogs.h"),"w").write(emit(imgs))
    print("wrote vmprogs.h")
