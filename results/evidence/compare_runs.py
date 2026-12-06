# Usage: python3 compare_runs.py <baseline_episodes.csv> <candidate_episodes.csv>
import csv,statistics as s,sys,collections
def load(f):
    d={}
    for x in csv.DictReader(open(f)):
        if x['split']=='evaluation' and x['strategy']=='enhanced_adversarial': d[(x['scenario'],x['seed'])]=x
    return d
a,b=load(sys.argv[1]),load(sys.argv[2])
def rep(n,d):
    v=[float(x['net_pnl_ticks']) for x in d.values()]
    print(f"{n:10} n={len(v)} mean {s.mean(v):8.0f} ±{2.01*s.stdev(v)/len(v)**.5:6.0f} median {s.median(v):7.0f} win% {100*sum(x>0 for x in v)/len(v):3.0f} worst {min(v):8.0f} MaxDD {s.mean(float(x['max_drawdown_ticks']) for x in d.values()):7.0f}")
rep('baseline',a); rep('combined',b)
df=[float(b[k]['net_pnl_ticks'])-float(a[k]['net_pnl_ticks']) for k in a]
print(f"paired delta {s.mean(df):.0f} ±{2.01*s.stdev(df)/len(df)**.5:.0f}  improved {sum(x>0 for x in df)}/{len(df)}")
for sc in dict.fromkeys(k[0] for k in a):
    x=[float(a[k]['net_pnl_ticks']) for k in a if k[0]==sc]; y=[float(b[k]['net_pnl_ticks']) for k in b if k[0]==sc]
    print(f"  {sc:22} base {s.mean(x):8.0f}  comb {s.mean(y):8.0f}")
