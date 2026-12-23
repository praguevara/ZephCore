"""inject.py RX TX IMAGEN MODOS REPS OUT : arma fallo, lo provoca con la M1 y sigue sin TX local"""
import sys,time,csv,serial
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from probe import ask,expect
from candidate_soak import snapshot
rxp,txp,img,modes,reps,out=sys.argv[1:7]
def J(c='inj'):
    r=ask(rx,c); assert r.startswith('J '),r
    return {k:int(v,16 if k in('iraw','last') else 10) for k,v in (x.split('=') for x in r.split()[1:])},r
def probe(k):
    global n
    n=n%255+1; time.sleep(1.2); expect(tx,f'lab {k}{n:03}','QUEUED'); t=time.monotonic()
    while ask(tx,'lab')!=f'LAB TX {n}':
        if time.monotonic()-t>35: raise TimeoutError(n)
        time.sleep(.05)
    time.sleep(.4)
with serial.Serial(rxp,115200,timeout=.3,exclusive=True) as rx, serial.Serial(txp,115200,timeout=.3,exclusive=True) as tx:
    time.sleep(.5); expect(rx,'board','T1000-E'); expect(tx,'board','ThinkNode M1'); expect(rx,'get radio','> 869.618,62.5,7,6')
    duty=ask(rx,'get rxduty'); n=int(ask(tx,'lab').split()[-1]); w=csv.writer(open(out,'a'))
    print('##',img,'rxduty',duty,flush=True)
    a,_=J(); [probe(k) for k in 'MT']; b,r=J(); print('control',b['match']-a['match'],'/2',r,flush=True)
    for m in map(int,modes):
        for i in range(int(reps)):
            s0=snapshot(rx); a,_=J(f'inj {m}'); probe('MT'[i%2]); b,rb=J()
            tries=1
            while b['done']==a['done'] and tries<4: probe('MT'[tries%2]); b,rb=J(); tries+=1
            print(f'modo {m} rep {i+1} consumida',b['done']-a['done'],rb,flush=True)
            c0,_=J(); rec=[]
            for k in 'MTTM':
                x,_=J(); probe(k); y,_=J(); rec.append(y['match']-x['match'])
            z,rz=J(); s1=snapshot(rx); deaf=sum(rec)==0
            print('   despues',rec,'sent',s1['sent']-s0['sent'],rz,flush=True)
            if deaf:
                time.sleep(30); q,rq=J(); s2=snapshot(rx); print('   +30 s sin tocar sent',s2['sent']-s0['sent'],rq,flush=True)
                print('   rearme mt.enable off/on',ask(rx,'mt.enable off'),ask(rx,'mt.enable on')); t=time.monotonic()
                while snapshot(rx)['sent']==s2['sent'] and time.monotonic()-t<60: time.sleep(.5)
                print('   TX posterior al rearme: sent',snapshot(rx)['sent']-s2['sent'],f'a {time.monotonic()-t:.0f} s',flush=True); time.sleep(3)
                x,_=J(); [probe(k) for k in 'MT']; y,ry=J(); print('   tras rearme',y['match']-x['match'],'/2',ry,flush=True)
            w.writerow([img,duty,m,i+1,b['done']-a['done'],b['iop'],hex(b['iraw']),b['op'],b['cbnull'],z['op'],z['cbnull'],z['rec']-a['rec'],z['wake']-b['wake'],z['irqs']-b['irqs'],sum(rec),4,s1['sent']-s0['sent']])
