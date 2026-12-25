from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import csv,os,random,subprocess,itertools as it,sys,time
os.chdir(Path(__file__).resolve().parent)
baseline='285:5.7:30:7:8.5:6.5:75:65'
sets=[baseline,'245:5.5:26:8:8:5.5:75:65','220:5.3:26:8:6.5:5:75:65','215:5.2:24:8:6:4.5:85:75','230:5.3:25:8:7:5:80:70','205:5:25:8:6.5:5:75:65']
mix='B V Z T C M25'.split()
def run(name,versions,pairs,maps,seeds,pilots=(0,1,2),threads=12):
 tasks=[f'{v} {p} {m} {s} {a} {b}' for v,p,m,s,(a,b) in it.product(versions,pilots,maps,seeds,pairs)]
 random.Random(714).shuffle(tasks)
 print(name,len(tasks)*2,'games',flush=True)
 def worker(i):
  tasks0=tasks[i::threads]
  p=subprocess.run(['obj/benchproduction.exe' if versions==['V3'] else 'obj/bench.exe'],text=True,capture_output=True,input='\n'.join(tasks0)+'\n',check=True)
  assert len(p.stdout.splitlines())==len(tasks0)*2
  return p.stdout
 start=time.time()
 with open(name+'.csv','w') as f, ThreadPoolExecutor(threads) as pool:
  f.write('version,pilot,map,seed,a,b,flip,winner,ticks,alive_a,alive_b,cliff_a,cliff_b\n')
  for line in pool.map(worker,range(threads)): f.write(line);f.flush()
 print('Seconds',round(time.time()-start,1),flush=True)
 show(name)
def pct(g):return round(sum(r['winner']=='0'for r in g)/len(g)*100,1)
def show(name):
 g=list(csv.DictReader(open(name+'.csv')))
 for v in sorted(set(r['version'] for r in g)):
  s=[r for r in g if r['version']==v]
  for group in (False,True):
   q=[r for r in s if (r['a'] in mix)==group]
   if not q:continue
   def rate(a):
    rows=[r for r in q if a==r['a'] or (group and a==r['b'])]
    return round(sum(r['winner']==('0' if a==r['a'] else '1') for r in rows)*100/len(rows),1)
   names=set(r['a'] for r in q)
   if group:names.update(r['b'] for r in q)
   print(v,'mixed' if group else 'vs mixed',' '.join(f'{a}:{rate(a)}'for a in sorted(names)))
if __name__=='__main__':
 if len(sys.argv)>1:show(sys.argv[1])
 else:run('sweep',sets,list(it.product(['M','R','K'],['B','V','C','M25'])),range(3),[214])

