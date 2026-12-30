"""Decode U31EV. Durations in microseconds. FIFO swap stages are proxies, never panel FPS."""
from collections import Counter, defaultdict
import json, math, re, sys
from pathlib import Path

def analyze(lines):
    series=defaultdict(list)
    count=Counter()
    last={}
    pending={}
    cursor=None
    ends=lost=tx=0
    def gap(reason,n=1):
        count[reason]+=n
        count['interrupted_pairs']+=len(pending)
        pending.clear()
        last.clear()
    def advance(index):
        nonlocal cursor
        if cursor is not None:
            if index<cursor: raise ValueError('reordered trace or new boot, split capture')
            if index>cursor: gap('missing',index-cursor)
        else: count['pre_capture']=index
        cursor=index
    dirty=False
    for line in lines:
        if line.startswith('U31END '):
            _,end,l,q=line.split()
            advance(int(end))
            if int(l)<lost or int(q)<tx: raise ValueError('counter reset')
            lost,tx=int(l),int(q)
            ends+=1
            dirty=False
        elif line.startswith('U31EV '):
            _,index,*items=line.split()
            advance(int(index))
            dirty=True
            if not 1<=len(items)<=5: raise ValueError('invalid batch')
            for item in items:
                cursor+=1
                if item in ('X1','X2'):
                    gap('busy' if item=='X1' else 'overwritten')
                    continue
                m=re.fullmatch(r'([RTEHSFAODB])(\d+)@(\d+)',item)
                if not m: raise ValueError('malformed event '+item)
                k=m[1]
                i,t=map(int,m.groups()[1:])
                count[k]+=1
                if k=='B':
                    gap('transfer_error')
                    continue
                if k in 'RTHSAD' and k in last:
                    if t>=last[k]: series[k+'_interval'].append(t-last[k])
                    else: gap('clock_order')
                last[k]=t
                if k in 'RSA':
                    if (k,i) in pending: raise ValueError('duplicate open sequence')
                    pending[k,i]=t
                elif k!='H':
                    key=({'T':'R','E':'R','O':'A','D':'A','F':'S'}[k],i)
                    if key not in pending:
                        count['unmatched_'+k]+=1
                        continue
                    start=pending[key]
                    if t<start: raise ValueError('negative elapsed time')
                    series[key[0]+k].append(t-start)
                    if k=='O':
                        if ('O',i) in pending: raise ValueError('duplicate offer')
                        pending['O',i]=t
                    else:
                        del pending[key]
                        if k=='D' and ('O',i) in pending:
                            offer=pending.pop(('O',i))
                            if offer>t: raise ValueError('completion before offer')
                            series['OD'].append(t-offer)
    if not ends: raise ValueError('no complete U31 report')
    count.update(reports=ends,writer_drops=lost,short_writes=tx,incomplete_tail=int(dirty))
    for k,_ in pending: count['open_'+k]+=1
    summary={k:dict(n=len(v),mean=round(sum(v)/len(v),2),p95=sorted(v)[math.ceil(.95*len(v))-1],maximum=max(v)) for k,v in series.items()}
    return dict(counts=dict(count),observed_us=summary,panel_fps=None)

if __name__=='__main__':
    with Path(sys.argv[1]).open(encoding='utf8',errors='replace') as f:
        print(json.dumps(analyze(f),indent=2))
