from verify import *
from collections import Counter
import json
names={'M':'50 近战','R':'纯远程（18 火 16 冰 16 水）','K':'4 哨兵 + 46 远程','G':'纯远程（10 火 30 冰 10 水）','M48':'2 哨兵 + 48 近战','S':'50 哨兵','F':'50 火攻','I':'50 冰投','W':'50 喷水'}
def load(v):
    rows=list(csv.DictReader(open('test_'+v+'.csv')))
    keys=Counter((int(r['pilot']),int(r['map']),int(r['seed']),r['a'],r['b'],int(r['flip'])) for r in rows)
    expected=Counter((p,m,s,a,b,f) for p,m,s,(a,b),f in it.product(range(3),range(9),[70431,97213],pairs,range(2)))
    assert keys==expected and all(r['winner'] in ('0','1','-1') for r in rows)
    return rows
v1,v3=map(load,['V1','V3'])
def outcomes(rows,a):
    return [(-1 if r['winner']=='-1' else int(r['ab'[int(r['winner'])]]==a)) for r in rows if a in (r['a'],r['b'])]
def wr(rows,a):
    q=outcomes(rows,a)
    return f'{100*q.count(1)/len(q):.1f}%'
def wdl(rows,a):
    q=outcomes(rows,a)
    return '/'.join(str(q.count(i)) for i in (1,-1,0))
out=[]
def line(s=''):out.append(s)
def row(*xs):line('| '+' | '.join(map(str,xs))+' |')
def header(*xs):line();row(*xs);row(*['---']*len(xs))
c=json.loads(Path('../config.json').read_text('utf8'))
m=c['classes']['MELEE']
line('# 元素战争·锋刃 V3 配兵测试')
line()
line('每种兵都有固定属性。50 个位置可以自由选择，重复选取同一兵种不会改变属性。')
line()
line(f"近战兵的生命从 285 调为 {m['hp']}，移速从 5.7 调为 {m['speed']}，视野从 11.5 缩到 {m['vision']}。单段突进从 8.5 格改为 {m['dash_distance']} 格，用完两段冷却 {m['dash_cd_full_ticks']/10} 秒。推击从 6.5 格缩为 {m['push_distance']} 格，冷却 {m['push_cd_ticks']/10:g} 秒。普攻每次 {m['attack_damage']} 伤，间隔 {m['attack_cd_ticks']/10} 秒。前排需要靠哨兵与信号塔提前发现目标。")
line()
line('冰投手最短瞄准距离从 4.2 格改为 5 格，爆炸半径从 2.9 格缩到 2.4 格，冷却从 2.1 秒改为 2.2 秒。水冰冻结从 1.2 秒缩至 1 秒。近战突入后，冰投手仍能用爆炸边缘命中敌人。')
line('\n## 对 6 套混编的胜率')
line('\n原版参数和 V3 各 7,452 局。每行每版 648 局，公开图 216 局、隐藏图 432 局。胜率按胜场除以总场数计算，平局不计胜。')
header('阵容','原版','V3','V3 胜/平/负','公开图','隐藏图')
for a,n in names.items():
    row(n,wr(v1,a),wr(v3,a),wdl(v3,a),wr([r for r in v3 if int(r['map'])<3],a),wr([r for r in v3 if int(r['map'])>=3],a))
if Path('holdout.csv').is_file() and Path('holdout.csv').stat().st_size>1000:
    extra=list(csv.DictReader(open('holdout.csv')))
    assert len(extra)==1620 and all(r['seed']=='857173' and r['version']=='V3' for r in extra)
    line('\n## 额外验证')
    line('\n参数确定后，换用此前没有参与筛选的种子 857173。其他条件保持不变，另跑 1,620 局。每行 324 局，未合并进上表。')
    header('阵容','胜/平/负','胜率')
    for a in list(names)[:5]:row(names[a],wdl(extra,a),wr(extra,a))
line('\n## 不同操作与地形下的 V3 胜率')
line('\n双方使用同一套操作逻辑。基础组使用通用战术，强陪练组加强了寻路、推崖与建塔，突击组在强陪练基础上优先切后排，远程边打边退。三者共用部分代码。')
header('阵容','基础','强陪练','突击')
for a in list(names)[:5]:row(names[a],*(wr([r for r in v3 if int(r['pilot'])==i],a) for i in range(3)))
header('地图','全近战','纯远程','4 哨兵 + 46 远程','重冰远程','2 哨兵 + 48 近战')
for i in range(9):row(('公开' if i<3 else '隐藏')+str(i),*(wr([r for r in v3 if int(r['map'])==i],a) for a in list(names)[:5]))
line('\n## 混编之间的循环赛')
line('\n下表仅统计混编相互交手的 1,620 局，每套阵容 540 局。人数按哨兵、近战、火攻、冰投、喷水排列。另测的 4 哨兵远程队为 4/0/6/31/9。')
header('代号','各兵种人数','原版','V3','V3 胜/平/负')
for a in mix:
    t,u=([r for r in g if r['a'] in mix] for g in (v1,v3))
    roster=Path('lab.cpp').read_text('utf8').split('{"'+a+'",{')[1].split('}')[0].replace(',','/')
    row(a,roster,wr(t,a),wr(u,a),wdl(u,a))
line('\n## 公开引擎交叉检查')
line('\n另用正式引擎运行 --bench。3 张公开图上 6 支内置队两两对战，每对 12 局，共 180 局。各队有自己的操作风格，其中一队会根据对手调整配兵。逐对胜场见 [builtin.log](builtin.log)。')
line('\n全近战赢 12/60（20.0%），全远程赢 17/60（28.3%）。排除双方彼此交手的 12 局后，面对 4 支混编或反选队，全近战赢 5/48（10.4%），全远程赢 12/48（25.0%）。')
line('\n## 如何看待极端阵容')
line('\n同等操作下，全近战在突击组从原版的 '+wr([r for r in v1 if r['pilot']=='2'],'M')+' 变为 '+wr([r for r in v3 if r['pilot']=='2'],'M')+'。2 哨兵搭配 48 近战在这组仍有 '+wr([r for r in v3 if r['pilot']=='2'],'M48')+'。选人时补视野仍值得尝试。')
def strongest(a):
    rate,idx=max((float(wr([r for r in v3 if r['map']==str(i)],a)[:-1]),i) for i in range(9))
    return f'地图 {idx}（{rate:.1f}%）'
line('\n全近战表现最好的场地是'+strongest('M')+'，18 火 16 冰 16 水最强的场地是'+strongest('R')+'。建议 9 张地图等权、同种子换边。按图反选仍有收益。')
line('\n## 如何复核')
line('\n3 张公开图、6 张隐藏图，每张地图使用 70431 和 97213 两个种子。每个阵容组合用 3 套控制器分别跑同种子换边，包含先手互换。每局重新创建机器人，校验实际选兵。参数筛选与复核使用了同一组地图，不能把结果视为对新地图或新算法的保证。')
line('\n测试使用进程内对战和固定配兵，关闭控制器的后台线程，保留完整浮点精度。没有使用选手代码，也没有测试选手临场反选、外部通信耗时或超时。两版使用同一套控制器并按对应射程决策。公开引擎的 --bench 是另一项 180 局的六队循环赛，包含极端阵容互打，不计入上表。')
line('\n在 V3 的 balance 目录依次执行以下命令。运行 verify.py 会重写对应版本的逐局 CSV。winner 列的 0 和 1 代表 a 队和 b 队获胜，-1 代表平局。')
line('\n~~~powershell\n.\\compile.bat\npython -B verify.py V1\n.\\compile.bat production\npython -B verify.py V3\npython -B holdout.py\npython -B report.py\n~~~')
Path('平衡报告.md').write_text('\n'.join(out)+'\n','utf8')
print('\n'.join(x for x in out if x.startswith('|') and '---' not in x))
