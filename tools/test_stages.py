from stages import analyze
a='DBY-U39 TILE: t=0 s=0 p=0 e=0 c=0 w=0 q=0 bad=0\n'
b='DBY-U39 TILE: t=88 s=12 p=1000 e=2000 c=3000 w=1400000 q=100 bad=0\n'
s=analyze(a+'DBY-U39 TILE: busy=1\n'+b)
assert s['busy']==1 and s['mean_ms']['wait_complete']==14 and s['scalar']==12
for bad in [a,b+a,a+a,a+b.replace('q=100','q=2'),a+b.replace('bad=0','bad=1'),a+b[:-3]]:
 try:analyze(bad)
 except ValueError:continue
 raise AssertionError('bad data accepted')
print('PASS successful V3 counts, durations, concurrent report, invalid inputs')
