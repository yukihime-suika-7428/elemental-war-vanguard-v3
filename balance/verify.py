from measure import *
pairs=list(it.product(['M','R','K','M48','G','I','F','W','S'],mix))+list(it.combinations(mix,2))
if __name__=='__main__':
 v=sys.argv[1]
 if v not in ('V1','V3'):raise SystemExit('Expected V1 or V3')
 run('test_'+v,[baseline] if v=='V1' else ['V3'],pairs,range(9),[70431,97213])

