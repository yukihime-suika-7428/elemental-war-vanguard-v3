from pathlib import Path
import os,sys,re
os.chdir(Path(__file__).parent)
d=Path('obj');d.mkdir(exist_ok=True)
def src(p):return Path('../'+p).read_text('utf-8-sig')
def emit(p,s):(d/p).write_text(s,'utf8')
for name in ['common','engine','bot_sdk','builtin_bots']:
 s=src('src/'+name+'.hpp')
 if name=='common' and 'production' not in sys.argv:
  s=s.replace('22.0f, 22}', '22.0f, 21}')
  s=re.sub(r'inline constexpr (.*? (?:VANGUARD|DASH_DISTANCE|PUSH_DISTANCE|DASH_COOLDOWN|PUSH_COOLDOWN))',r'inline \1',s)
  s=s.replace('namespace elemwar {','namespace elemwar { inline float iceBlind=4.2f, iceSplash=2.9f; inline int iceCD=21, freeze=12;').replace('22.0f, 21}', '22.0f, iceCD}')
  s='#define EXPERIMENT\n'+s
 if name=='engine' and 'production' not in sys.argv:
  for original,variable in [('L < 5.f','L < iceBlind'),('nd * 5.f','nd * iceBlind'),('r <= 2.4f','r <= iceSplash'),('r / 2.4f','r / iceSplash'),('victim.freeze_timer = 10;', 'victim.freeze_timer = freeze;'),('victim.freeze_immune = 42;', 'victim.freeze_immune = freeze+32;')]:
   assert original in s, original
   s=s.replace(original,variable)
 if name=='bot_sdk':s=s.replace('int bg = capped - 1;','int bg = 0;')
 emit(name+'.hpp',s)
emit('hidden_maps.hpp',src('host/hidden_maps.hpp').replace('../src/common.hpp','common.hpp'))
emit('strong.hpp',src('sparring/sparring_strong.cpp').split('int main(')[0].replace('../src/',''))

