"""Measure U39 handoff counters, never panel FPS."""
import re,sys,json
from pathlib import Path
def analyze(text):
    blocks=re.split(r'^=== DBY-U39 POST-GPU REPORT sec=(\d+) ===\r?$',text,flags=re.M)
    rows=[]
    for sec,body in zip(blocks[1::2],blocks[2::2]):
        values={}
        for tag,fields in [('ROTGPU','wait legacy offered ok fail shotErr'),('GOP','ok fail abandon fallback'),('PERF','n rot')]:
            lines=re.findall('^DBY-U39 '+tag+': '+('k=2 ' if tag=='PERF' else '')+'(.*)$',body,re.M)
            if len(lines)!=1:break
            for field in fields.split():
                match=re.findall(r'(?:^| )'+field+r'=(\d+)(?=\s|$)',lines[0])
                if len(match)!=1:raise ValueError((sec,tag,field))
                values[tag+'.'+field]=int(match[0])
        else:rows.append(dict(sec=int(sec),**values))
    if len(rows)<2:raise ValueError('need two complete U39 reports')
    # Multiple diagnostic bursts share the integer second. Verify every counter
    # before reducing each group to its last sample for nonzero intervals.
    full=len(rows)
    for a,b in zip(rows,rows[1:]):
        if any(b[k]<a[k] for k in a) or a['PERF.rot']!=b['PERF.rot']:
            raise ValueError('counter reset or orientation change inside capture')
    rows=list({r['sec']:r for r in rows}.values())
    if len(rows)<2:raise ValueError('no positive-duration interval')
    deltas=[]
    for a,b in zip(rows,rows[1:]):
        if a['PERF.rot']!=b['PERF.rot'] or b['PERF.rot'] not in (1,2):raise ValueError('orientation changed or portrait')
        d={k:b[k]-a[k] for k in a}
        if min(d.values())<0 or d['sec']==0:raise ValueError('counter reset or invalid interval')
        deltas.append(d)
    totals={k:sum(d[k] for d in deltas) for k in deltas[0]}
    return dict(reports=full,same_second=full-len(rows),partial=(len(blocks)-1)//2-full,first=rows[0],last=rows[-1],increments=totals,active_intervals=sum(d['ROTGPU.ok']>0 for d in deltas),panel_fps=None)
if __name__=='__main__':
    print(json.dumps(analyze(Path(sys.argv[1]).read_text(encoding='utf8',errors='replace')),indent=2))
