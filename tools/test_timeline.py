from timeline import analyze
def run(s):return analyze(s.splitlines())
s='U31EV 90 R1@1 T1@6 H0@7 A12@9 S33@10\nU31EV 95 F33@20 O12@21 D12@27 A13@40 D13@70\nU31END 100 0 0'
d=run(s)
assert d['panel_fps'] is None
assert {k:v['p95'] for k,v in d['observed_us'].items()}==dict(RT=5,SF=10,AO=12,AD=30,OD=6,A_interval=31,D_interval=43)
d=run('U31EV 5 A1@2\nU31EV 7 D1@5 X1 X2\nU31END 10 2 3')
assert 'AD' not in d['observed_us']
assert all(d['counts'][k]==1 for k in ('missing','unmatched_D','busy','overwritten'))
assert d['counts']['writer_drops']==2 and d['counts']['short_writes']==3
for bad in ('','U31EV 1 xx\nU31END 2 0 0',s+'\nU31EV 99 A1@2',s+'\nU31EV 100 A2@3 D2@2'):
    try:run(bad)
    except ValueError:continue
    raise AssertionError(bad)
print('PASS independent swap/fence IDs, P95, gaps, invalid input, duplicate batches, negative elapsed')
