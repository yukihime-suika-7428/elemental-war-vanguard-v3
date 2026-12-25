from pathlib import Path
import tempfile,zipfile,os,subprocess,shutil,sys
from hashlib import sha256
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'host'))
import make_workspaces as kit
root=kit.ROOT
seats=root/'players'
assert len(list(seats.iterdir()))==12
with tempfile.TemporaryDirectory(prefix='elemwar_check_') as tmp:
 kit.PLAYERS_DIR=Path(tmp)
 kit.make_workspace('sample')
 sample=Path(tmp)/'sample'
 files=[p.relative_to(sample) for p in sample.rglob('*') if p.is_file()]
 assert len(files)==14,len(files)
 assert all('host' not in str(p) and 'hidden' not in str(p) for p in files)
 for name in kit.DEFAULT_PLAYERS:
  dst=seats/name
  assert set(files)==set(p.relative_to(dst) for p in dst.rglob('*') if p.is_file())
  assert (dst/'.player').read_text('utf8').strip()==name
  for f in files:
   if f.name=='.player':continue
   assert (dst/f).read_bytes()==(sample/f).read_bytes(),(name,f)
 print("Checked all 12 seats. No clocks started.")
 result=subprocess.run([sys.executable,'-B','clock.py','check'],cwd=sample,check=True,stdout=subprocess.PIPE,encoding='utf8',env={**os.environ,'PYTHONUTF8':'1'})
 print(result.stdout)
 assert result.stdout.count('[vs ')==3 and 'ERR ' not in result.stdout
 assert not (sample/'clock.json').exists()
with zipfile.ZipFile(root/'选手工作区_V3.zip','w',zipfile.ZIP_DEFLATED) as z:
 for seat in kit.DEFAULT_PLAYERS:
  for f in files:z.write(seats/seat/f,Path(seat)/f)
with zipfile.ZipFile(root/'选手工作区_V3.zip') as z:assert not z.testzip()

