from rotgpu import analyze
def sample(k,n):
 return f"""=== DBY-U39 POST-GPU REPORT sec={k} ===
DBY-U39 ROTGPU: wait={k} legacy=0 offered={n} ok={n} fail=0 shotErr=0
DBY-U39 GOP: ready=1 waits={k} tout=0 offer={n} ok={n} fail=0 abandon=0 fallback=0 rc=0
DBY-U39 PERF: k=2 n=0 sum=0 last=0 max=0 rot=1
"""
s=sample(1,2)+sample(3,10)
r=analyze(s)
assert r['increments']['ROTGPU.ok']==8 and r['increments']['PERF.n']==0 and r['panel_fps'] is None
for bad in (s+sample(4,1),s.replace('rot=1','rot=0'),sample(1,2),''):
 try:analyze(bad)
 except ValueError:continue
 raise AssertionError('bad input accepted')
print('PASS rotation counters, reset, portrait, incomplete data')
assert analyze(s+sample(3,14))['increments']['ROTGPU.ok']==12
for bad in (s+sample(3,1),sample(1,1)+sample(1,1)):
 try:analyze(bad)
 except ValueError:continue
 raise AssertionError('invalid same-second group')
print('PASS repeated seconds, monotonic counts and positive duration')
