"""U39 V3 completion times in microseconds, summed over sequence-checked successful transfers."""
from pathlib import Path
import sys,json,re
def analyze(text):
 rows=[];busy=0
 for line in text.splitlines():
  if not line.startswith('DBY-U39 TILE: '):continue
  if line=='DBY-U39 TILE: busy=1':
   busy+=1
   continue
  match=re.fullmatch('DBY-U39 TILE: '+' '.join(k+r'=(\d+)' for k in 't s p e c w q bad'.split()),line)
  if not match:raise ValueError(line)
  r=list(map(int,match.groups()))
  if r[7] or r[0]+r[1]>r[6]:raise ValueError('malformed or inconsistent completion')
  if rows and any(b<a for a,b in zip(rows[-1],r)):raise ValueError('counter reset')
  if rows and r[:2]==rows[-1][:2] and r!=rows[-1]:raise ValueError('time or sequence without successful completion')
  rows.append(r)
 if len(rows)<2:raise ValueError('incomplete telemetry')
 d=[b-a for a,b in zip(rows[0],rows[-1])]
 n=d[0]+d[1]
 if n<=0 or d[6]<n:raise ValueError('no valid interval')
 return dict(samples=len(rows),busy=busy,tiled=d[0],scalar=d[1],sequence_span=d[6],mean_ms={name:round(v/n/1000,4) for name,v in zip(('prior_wait','prepare_encode','commit','wait_complete'),d[2:6])},panel_fps=None)
if __name__=='__main__':print(json.dumps(analyze(Path(sys.argv[1]).read_text(encoding='utf8')),indent=2))
