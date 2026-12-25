"""Build a self-contained local viewer with an optional opening replay."""
from pathlib import Path
import json,re,sys
root=Path(__file__).resolve().parent
replay=Path(sys.argv[1]) if len(sys.argv)>1 else root.parent/'replays'/'official_12p'/'m4_carbon_vs_neon.json'
if not replay.is_file():
    replay=root/'demo.json'
data=json.loads(replay.read_text('utf-8-sig'))
def inline(m):
    name=m[1]
    if name=='demo_replay.js':
        js='window.DEMO_REPLAY='+json.dumps(data,ensure_ascii=False,separators=(',',':'))+';'
    else:
        js=(root/name).read_text('utf-8-sig')
    return '<script>\n'+re.sub('</script',r'<\\/script',js,flags=re.I)+'\n</script>'
s=re.sub(r'<script src="([a-zA-Z0-9_]+\.js)"></script>',inline,(root/'index.html').read_text('utf-8-sig'))
assert '<script src=' not in s
(root/'元素战争_实战回放.html').write_text(s,encoding='utf-8')
print('Opening replay',replay.name,'frames',len(data['frames']))
