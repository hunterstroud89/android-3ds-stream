
import socket, struct, time, statistics as S, sys
DUR=float(sys.argv[1]) if len(sys.argv)>1 else 15
def pkt(t,p): return struct.pack("<IHHI",0x53443341,t,0,len(p))+p
t0=time.time()
s=socket.create_connection(("192.168.1.100",8005),5); s.settimeout(0.3)
s.sendall(pkt(8,b"hello v-fake mode=0 sound=1 touchpad=0 swap_triggers=1"))
s.sendall(pkt(5,bytes([0,0,0,0,0,0,0,0])))
buf=b""; first=None; vt=[]; idr=[]; nalc={}; asz={}; at=[]; peak=0; clip=0; vbytes=0; abytes=0; tele=[]
while time.time()-t0<DUR:
    try: d=s.recv(262144)
    except socket.timeout: continue
    if not d: break
    buf+=d
    while len(buf)>=12:
        m,t,f,l=struct.unpack("<IHHI",buf[:12])
        if len(buf)<12+l: break
        p=buf[12:12+l]; buf=buf[12+l:]; now=time.time()-t0
        if t==1:
            vbytes+=len(p); nt=p[4 if p[:4]==b"\0\0\0\1" else 3]&31; nalc[nt]=nalc.get(nt,0)+1
            if nt in (1,5):
                if first is None: first=now
                vt.append(now)
                if nt==5: idr.append(len(p))
        elif t==2:
            abytes+=len(p); asz[len(p)]=asz.get(len(p),0)+1; at.append(now)
            a=struct.unpack("<%dh"%(len(p)//2),p[:len(p)//2*2])
            mx=max(abs(x) for x in a) if a else 0; peak=max(peak,mx); clip+=sum(1 for x in a if abs(x)>=32767)
        elif t==6 and len(p)>=8: tele.append(struct.unpack("<I",p[:4])[0]/100)
s.close()
gaps=[(b-a)*1000 for a,b in zip(vt,vt[1:])]
span=(vt[-1]-vt[0]) if len(vt)>1 else 0
print("first_video_s=%s frames=%d span=%.1fs fps=%.1f"%(None if first is None else round(first,2),len(vt),span,(len(vt)-1)/span if span else 0))
if gaps:
    print("gap_ms mean=%.1f stdev=%.1f p50=%.1f p95=%.1f max=%.1f bursts(<5ms)=%d"%(S.mean(gaps),S.pstdev(gaps),S.median(gaps),sorted(gaps)[int(len(gaps)*.95)],max(gaps),sum(1 for g in gaps if g<5)))
print("nals",nalc,"idr_sizes",idr,"video_kbps=%.0f"%(vbytes*8/DUR/1000))
print("audio chunk sizes",asz,"pkts/s=%.1f"%(len(at)/(at[-1]-at[0]) if len(at)>1 else 0),"kbps=%.0f"%(abytes*8/DUR/1000),"peak=%d clip=%d"%(peak,clip))
print("telemetry fps",tele)
