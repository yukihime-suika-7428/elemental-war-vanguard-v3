// Run with Node from any directory. No browser or replay changes required.
const fs=require('fs'), path=require('path'),assert=require('node:assert/strict');
global.window=global;
require('./webgl3d.js');
require('./battlefx.js');
const dir=path.join(__dirname,'../replays/official_12p');
let matches=0,total=0,wrong=0,last=0,maxBurst=0,badEdge=0;
for(const file of fs.readdirSync(dir).filter(n=>n.endsWith('.json'))){
  const data=JSON.parse(fs.readFileSync(path.join(dir,file),'utf8'));
  const meta=Object.fromEntries(data.units.map(([id,team,cls])=>[id,{team,cls}]));
  const frames=data.frames;
  if(frames.at(-1).t===frames.at(-2).t)frames.pop();
  const tracks=BattleFX.prepare(data,meta),seen=new Set(),counts=[0,0];
  tracks.forEach(({falls},i)=>{
    const fr=frames[i],newFalls=falls.filter(f=>f.born===fr.t/10);
    maxBurst=Math.max(maxBurst,newFalls.length);
    if(i===frames.length-1)last+=newFalls.length;
    for(const f of newFalls){
      assert(!seen.has(f.id)&&!fr.u.some(u=>u[0]===f.id));
      assert(frames[i-1].u.some(u=>u[0]===f.id&&u[1]===f.x&&u[2]===f.z));
      assert(Number.isFinite(f.life+f.yaw+f.travel+f.dx+f.dz));
      if(data.grid[Math.floor(f.ez+f.dz*f.travel)][Math.floor(f.ex+f.dx*f.travel)]!=='X')badEdge++;
      seen.add(f.id);counts[1-f.team]++;
    }
  });
  if(counts.some((n,team)=>n!==data.meta.cliff_kills[team])){
    if(wrong<4)console.log(file,counts,data.meta.cliff_kills);
    wrong++;
  }
  matches++;total+=seen.size;
}
console.log({matches,total,wrong,last,maxBurst,badEdge});
assert.equal(wrong,0);assert.equal(badEdge,0);
