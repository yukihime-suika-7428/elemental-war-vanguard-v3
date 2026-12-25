// Presentation-only replay tracks. No simulation state or changes to the recorded JSON.
(function(global){
  const {M4:M,GeoBuilder:G}=global.ElemGL3D;
  const {sin,cos,PI,hypot,max,min}=Math;
  const at=(x,y,z)=>M.translate(M.ident(),x,y,z);
  const color=(rgb)=>[...rgb,1];
  const amber=[1,.38,.035], gold=[1,.75,.22], fire=[1,.112,.012], frost=[.35,.81,1], mint=[.1,1,.68];
  const norm=(x,z)=>{const l=hypot(x,z)||1;return [x/l,z/l]};
  const ageLimit={fire_shot:.23,melee_hit:.27,ice_hit:.48,water_spray:.45,dash:.33,push:.34,
    melt:.57,rmelt:.57,vap:.57,freeze:.42,net_break:.78,sprayer_place:.27};
  // Clip each spoke of the water fan against opaque terrain. Holes permit sight.
  function spray(grid,x,z,tx,tz){
    const yaw=Math.atan2(tx-x,tz-z);
    return Array.from({length:11},(_,j)=>{
      const theta=(j-5)*PI*32/900;
      const dx=sin(yaw+theta),dz=cos(yaw+theta);
      let length=0;
      for(let i=1;i<=88;i++){
        const cell=grid[Math.floor(z+dz*i/8)]?.[Math.floor(x+dx*i/8)];
        if(!cell||cell==='#')break;
        length=i/8;
      }
      return {theta,length};
    });
  }
  // Replay v3 stores the point of elimination but no victim ID. Assign all
  // simultaneous deaths together, so a normal kill cannot steal a cliff victim.
  function assign(cost){
    // Minimum cost bipartite matching, with dummy columns for missing samples.
    const n=cost.length,m=max(n,cost[0].length),zeros=k=>Array(k+1).fill(0);
    const u=zeros(n),v=zeros(m),owner=zeros(m),via=zeros(m);
    for(let row=1;row<=n;row++){
      owner[0]=row;
      let col=0;
      const used=zeros(m),best=Array(m+1).fill(Infinity);
      do{
        used[col]=1;
        const i=owner[col];
        let step=Infinity,next=0;
        for(let j=1;j<=m;j++)if(!used[j]){
          const c=(cost[i-1][j-1]??1e5)-u[i]-v[j];
          if(c<best[j]){best[j]=c;via[j]=col}
          if(best[j]<step){step=best[j];next=j}
        }
        for(let j=0;j<=m;j++){
          if(used[j]){u[owner[j]]+=step;v[j]-=step}
          else best[j]-=step;
        }
        col=next;
      }while(owner[col]);
      while(col){const j=via[col];owner[col]=owner[j];col=j}
    }
    const result=[];
    for(let j=1;j<=m;j++)if(owner[j])result[owner[j]-1]=j-1;
    return result;
  }

  function fallsAt(prev,fr,meta,grid,points){
    if(!prev||prev.t===fr.t||!fr.ev?.some(e=>e[0]==='cliff_kill'))return [];
    const alive=new Set(fr.u.map(u=>u[0])),out=[],deaths=[];
    // The engine emits casualties just BEFORE the push that caused them.
    let push=null;
    for(let i=fr.ev.length-1;i>=0;i--){
      const [kind,team,x,z,tx,tz]=fr.ev[i];
      if(kind==='push')push={team,x,z,dir:norm(tx-x,tz-z)};
      else if(kind==='kill'||kind==='cliff_kill'){
        const cliff=kind==='cliff_kill';
        const point=cliff&&points?.find(h=>h.team===team&&hypot(h.x-x,h.y-z)<.073);
        deaths.push({cliff,team,x:point?.x??x,z:point?.y??z,push:push?.team===team?push:null});
      }else push=null;
    }
    for(const side of [0,1]){
      const gone=prev.u.filter(u=>meta[u[0]]?.team===side&&!alive.has(u[0]));
      const group=deaths.filter(d=>d.team===1-side);
      if(!gone.length||!group.some(d=>d.cliff))continue;
      const costs=group.map(d=>gone.map(([,x,z])=>{
        const dx=d.x-x,dz=d.z-z,r=hypot(dx,dz);
        if(!d.cliff)return 2*r*r;
        if(!d.push)return r*r;
        const [a,b]=d.push.dir;
        return .17*r*r+4*(dx*b-dz*a)**2+6*min(0,dx*a+dz*b)**2;
      }));
      const match=assign(costs);
      group.forEach((d,i)=>{
        const unit=gone[match[i]];
        if(!d.cliff||!unit)return;
        const [id,x,z,,fx,fz]=unit,dist=hypot(d.x-x,d.z-z);
        let [dx,dz]=dist>.08?norm(d.x-x,d.z-z):d.push?.dir||norm(-fx,-fz);
        // Continue the impulse into open air. Stop short of the opposite
        // bank, even for diagonal exits and single-cell cracks.
        const open=(a,b)=>grid[Math.floor(b)]?.[Math.floor(a)]==='X';
        let best=-Infinity,travel=0;
        const initial=Math.atan2(dx,dz);
        for(const offset of [0,.32,-.32,.68,-.68,1.16,-1.16,1.57,-1.57,2.36,-2.36,PI]){
          const a=sin(initial+offset),b=cos(initial+offset);
          let l=0;
          for(let j=1;j<=27&&open(d.x+a*j*.1,d.z+b*j*.1);j++)l=j*.1;
          const merit=l-1.24*Math.abs(offset);
          if(l>0&&merit>best){best=merit;travel=max(.04,l-.23);dx=a;dz=b}
        }
        const cross=.135+min(.225,.041*dist);
        out.push({id,team:side,cls:meta[id].cls,x,z,yaw:Math.atan2(fx,fz),
          ex:d.x,ez:d.z,dx,dz,travel,cross,born:fr.t/10,life:cross+.62});
      });
    }
    return out;
  }

  function fallPose(f,age){
    const q=min(1,age/f.cross),v=max(0,(age-f.cross)/.62);
    const air=1-(1-v)**2,along=q*(1.4-.4*q);
    const x=f.x+(f.ex-f.x)*along+f.dx*f.travel*air;
    const z=f.z+(f.ez-f.z)*along+f.dz*f.travel*air;
    const y=.82*q+.34*q*(1-q)+.78*v-7.1*v*v;
    return {x,y,z,q,v};
  }
  function drawFalls(r,frame,t,blue,red,withGear){
    for(const f of frame.falls){
      const age=t-f.born;
      if(age<0||age>=f.life)continue;
      const {x,y,z,q,v}=fallPose(f,age);
      const sign=f.id%2?1:-1,spin=1+.21*sin(f.id*37);
      const flash=max(0,1-age*8);
      const size=1-.53*v*v;
      const dir=Math.atan2(f.dx,f.dz);
      // Solid models share the normal depth pass: the near cliff occludes
      // them as they drop. Their rings, shadows and health bars stay off.
      r.drawContestant(f.team?red:blue,f.cls,f.team,x,y,z,f.yaw,'fall',t,1.95*size,{
        skipRing:true,withGear,attackPhase:0,phaseOffset:f.id*.37,
        tint:flash?[1,.78,.41,.52*flash]:[.05,.09,.21,.82*v*v],
        fall:{dir,tilt:.81*q+(1.65+spin)*v,roll:sign*(.16*q+1.7*v)*spin,
          wave:age*21*spin,reach:min(1,age*12)}
      });
      const c=global.ElemGL3D.TEAM_RGB[f.team].glow;
      // Two tapered streaks follow the actual arc instead of pointing down
      // through the bridge. Short trails keep a group fall readable.
      for(const side of [-1,1]){
        let last=null;
        for(let j=0;j<4;j++){
          const p=fallPose(f,max(0,age-.038*j)),w=.31*side*size;
          const point=[p.x+f.dz*w,p.y+.8*size,p.z-f.dx*w];
          if(last&&age>.038*(j-1)&&v<.84)
            r.drawBeam(...last,...point,.041*(4-j),c,.69*(1-v),.66);
          last=point;
        }
      }
      if(v>0&&v<.76){
        for(let j=0;j<3;j++){
          const w=sin(11*f.id+j*2.1)*v*.88,l=v*(.55+.51*j);
          const m=at(f.ex+f.dx*l+f.dz*w,.06+v*(1.8+j*.64)-6*v*v,f.ez+f.dz*l-f.dx*w);
          const a=.135*(1-v);
          r.draw(r.mCrystal,M.scale(M.rotZ(m,j+v*8),a,a*2,a),color(j===0?gold:[.4,.57,.76]),.22);
        }
      }
    }
  }

  function prepare(data,meta){
    // Old files omit projectile IDs. Associate a bolt only when its forward
    // prediction agrees with a recorded point of the same class and side.
    let prior=[],lastTick=0;
    const recent=new Map(),events=[];
    const points=new Map();
    for(const h of data.highlights||[])if(h.type==='cliff_kill'){
      if(!points.has(h.t))points.set(h.t,[]);
      points.get(h.t).push(h);
    }
    let falling=[];
    return data.frames.map((fr,index)=>{
      falling=falling.filter(f=>f.born+f.life>fr.t/10);
      falling.push(...fallsAt(data.frames[index-1],fr,meta,data.grid,points.get(fr.t)));
      const poses=new Map(),shots=[],dt=fr.t-lastTick;
      const starts=[];
      for(const e of fr.ev||[]){
        let [et,team,x1,y1,x2,y2,val]=e;
        if(et==='fire_shot')starts.push({team,cls:2,x:x1,z:y1,dir:norm(x2-x1,y2-y1),power:min(1,max(0,(hypot(x2-x1,y2-y1)-10)/8))});
        if(ageLimit[et])events.push({et,rays:et==="water_spray"?spray(data.grid,x1,y1,x2,y2):null,team,x1,y1,x2,y2,val,born:fr.t/10,life:ageLimit[et]});
      }
      for(const u of fr.u){
        const [id,x,z,,fx,fz,,frozen,anim]=u;
        if(frozen || anim>=3)recent.delete(id);
        if(anim===2||anim===5){
          const shove=anim===5&&fr.ev.find(e=>e[0]==='push'&&e[1]===meta[id].team&&hypot(e[2]-x,e[3]-z)<.15);
          recent.set(id,{tick:fr.t,anim,fx:shove?shove[4]-x:fx,fz:shove?shove[5]-z:fz});
          if(meta[id].cls===0)starts.push({team:meta[id].team,cls:0,x,z,dir:norm(fx,fz),power:0});
        }
        if(recent.has(id)&&fr.t-recent.get(id).tick<3)poses.set(id,recent.get(id));
      }
      for(const [team,cls,x,z] of fr.pr||[]){
        const speed=cls===2?3.2:2.8;
        let best,err=.82;
        for(const p of [...starts,...prior]){
          if(p.used||team!==p.team||cls!==p.cls)continue;
          const d=p.sample?dt*speed:speed+(cls===2?.5:.4);
          const dx=x-p.x,dz=z-p.z;
          const miss=p.dir?hypot(dx-p.dir[0]*d,dz-p.dir[1]*d):Math.abs(hypot(dx,dz)-d)+.18;
          if(miss<err){best=p;err=miss}
        }
        if(best)best.used=true;
        const dir=best?norm(x-best.x,z-best.z):null;
        const shot={team,cls,x,z,dir,power:best?.power||0,sample:true};
        if(best?.sample){best.to=shot;best.dir=dir}
        if(best && !best.sample)shot.launch=best;
        shots.push(shot);
      }
      // Scout fire can fall between two recorded ticks.
      for(const p of shots)if(!p.dir){
        let err=.9;
        for(const u of fr.u){
          if(meta[u[0]].team!==p.team||meta[u[0]].cls!==p.cls)continue;
          const d=norm(u[4],u[5]),l=p.cls===2?3.7:3.2;
          const miss=hypot(p.x-u[1]-d[0]*l,p.z-u[2]-d[1]*l);
          if(miss<err){err=miss;p.dir=d}
        }
      }
      prior=shots;lastTick=fr.t;
      while(events.length && events[0].born+events[0].life<fr.t/10)events.shift();
      // Let the final knockback finish after the match clock has stopped.
      const tail=index===data.frames.length-1?max(0,...falling.map(f=>f.born+f.life-fr.t/10)):0;
      return {shots,poses,falls:falling,tail,pulses:events.filter(e=>e.born+e.life>=fr.t/10)};
    });
  }

  function arrowMeshes(r){
    if(r.fxArrow)return;
    const mesh=g=>r.createMesh(g.p,g.n,g.c);
    const g=new G();
    g.box(0,0,-.53,.062,.063,1.12,gold,amber);
    g.octa(0,0,.12,.215,.18,.42,[1,.91,.51]);
    for(const side of [-1,1])g.tri([0,0,.48],[side*.33,0,-.24],[0,.09,-.1],gold);
    g.octa(0,0,-.99,.18,.086,.27,fire);
    g.octa(0,0,-1,.085,.18,.23,amber);
    r.fxArrow=mesh(g);
    // A tapered three-dimensional ribbon with a forked outer flame.
    const f=new G();
    for(let i=0;i<8;i++){
      const p=i/8,q=(i+1)/8;
      const point=(t,a)=>[cos(a)*.155*(1-t),sin(a)*.155*(1-t)+.11*sin(t*11)*t,-t];
      for(let j=0;j<5;j++){
        const a=j*PI*.4,b=a+PI*.4;
        f.quad(point(p,a),point(q,a),point(q,b),point(p,b),[cos(a),sin(a),0],[1,.45*(1-p)**2+.035,.01]);
      }
    }
    r.fxTrail=mesh(f);
    const bow=new G();
    for(let side of [-1,1]){
      for(let i=0;i<6;i++){
        const a=i/6,b=(i+1)/6;
        const point=(v,off)=>[off,side*v*.51,.09-.23*v*v+.055*sin(v*PI*2)];
        bow.quad(point(a,-.039),point(b,-.039),point(b,.039),point(a,.039),[0,0,1],i%2?amber:gold);
        const z=point(a,0)[2];
        bow.box(0,(a+b)*.255*side,z,.064,.098,.086,amber,i%2?fire:amber);
      }
      bow.octa(0,side*.52,-.135,.076,.135,.075,gold);
    }
    r.fxBow=mesh(bow);
  }
  function arrow(r,m,t,power,opacity=1,travel=Infinity){
    arrowMeshes(r);
    const l=min(travel,3.25+power*1.63);
    r.glow(m[12],m[13],m[14],1.26*Math.hypot(m[0],m[1],m[2]),amber,.72*opacity);
    r.draw(r.fxArrow,m,[1,1,1,0],.58,opacity);
    const tail=M.translate(m,0,0,-.29);
    r.draw(r.fxTrail,M.scale(M.rotZ(tail,t*17),1.13,1.13,l),[1,1,1,0],.46,.86*opacity);
    r.draw(r.fxTrail,M.scale(M.rotZ(tail,-t*14),1.95,1.95,l*.78),color(fire),.48,.21*opacity);
    r.draw(r.mCrystal,M.scale(M.translate(m,0,0,-.27),.21,.22,.55),[1,.89,.38,1],.8,opacity);
    for(let i=0;i<5;i++){
      const p=(t*3+i*.39)%1;
      const spark=M.translate(m,sin(i*17)*p*.39,p*(.12+.36*cos(i)),-.38-p*l);
      r.draw(r.mCrystal,M.scale(spark,.092,.1,.32),color(i%2?gold:fire),.75,opacity*(1-p));
    }
  }
  function bow(r,root,draw,release,t,studio){
    arrowMeshes(r);
    const b=M.translate(root,.205,.335,.395);
    r.draw(r.fxBow,b,[1,1,1,0],.27);
    const notch=-.14-.24*draw;
    for(const sign of [-1,1]){
      const string=M.translate(b,0,sign*.25,(notch-.14)*.5);
      r.draw(r.mBox,M.scale(M.rotX(string,sign*Math.atan2(-.14-notch,.5)),.014,hypot(.5,.14+notch),.014),color(gold),.75);
    }
    if(release===null){
      r.draw(r.fxArrow,M.scale(M.translate(b,0,0,notch+.64),.57,.57,.56),[1,1,1,0],.45);
      const p=.13+.105*draw+.018*sin(32*t);
      const tip=M.translate(b,0,.012,notch+.57);
      r.gl.depthMask(false);
      r.glow(tip[12],tip[13],tip[14],.71,amber,.72);
      r.gl.depthMask(true);
      r.draw(r.mCrystal,M.scale(M.translate(b,0,.012,notch+.57),p,p*1.4,p),color(amber),.73);
    }else if(studio && release<1){
      r.gl.depthMask(false);
      arrow(r,M.scale(M.translate(b,0,0,.49+release*1.73),.53,.53,.53),t,1,Math.min(1,2.35*(1-release)),.64+release*3.1);
      r.gl.depthMask(true);
    }
  }
  function projectiles(r,frame,next,fr,delta,a,t){
    function bolt(p,x,z,opacity,travel){
      const dir=p.dir;
      if(!dir){
        r.draw(r.mCrystal,M.scale(at(x,1,z),.22,.22,.22),color(p.cls===2?amber:mint),.54,opacity);return;
      }
      const m=M.rotY(at(x,1.02,z),Math.atan2(...dir));
      if(p.cls===2)arrow(r,m,t,p.power,opacity,travel);
      else{
        r.draw(r.mCrystal,M.scale(m,.19,.16,.52),color(mint),.52,opacity);
        r.draw(r.mBox,M.scale(M.translate(m,0,0,-.72),.055,.055,1.48),color(mint),.59,.75*opacity);
      }
    }
    for(const p of frame.shots){
      const end=p.to||p;
      bolt(p,p.x+(end.x-p.x)*a,p.z+(end.z-p.z)*a,p.to?1:1-a);
    }
    for(const p of next.shots){
      if(!p.launch||next===frame)continue;
      const b=1-(1-a)*delta;
      if(b>0)bolt(p,p.launch.x+(p.x-p.launch.x)*b,p.launch.z+(p.z-p.launch.z)*b,min(1,b*3),max(.22,3.7*b-.58));
    }
    for(const [,sx,sz,tx,tz,prog] of fr.ib||[]){
      const p=min(1,prog+a*delta/5);
      const point=q=>[sx+(tx-sx)*q,2*(1-q)+.32*q+5.6*4*q*(1-q),sz+(tz-sz)*q];
      const m=M.rotY(M.rotX(at(...point(p)),t*6.5),t*5);
      r.draw(r.mCrystal,M.scale(m,1.06,1.27,1.06),color(frost),.28);
      for(let i=1;i<=4;i++){
        const q=max(0,p-.043*i),s=.32-i*.05;
        r.draw(r.mCrystal,M.scale(at(...point(q)),s,s*1.25,s),color(frost),.5,.81-i*.13);
      }
      const drop=at(tx,.072,tz);
      r.draw(r.mRing,M.scale(drop,2.4,.4,2.4),color(frost),.35,.38);
      r.draw(r.mRing,M.scale(drop,2.4*(1-p)+.02,.4,2.4*(1-p)+.02),color(frost),.53,.84);
    }
  }

  function impact(r,v,p,t){
    const k=1-p,burst=1-k*k;
    const yaw=Math.atan2(v.x2-v.x1,v.y2-v.y1);
    const base=M.rotY(at(v.x1,0,v.y1),yaw);
    function shards(x,y,z,count,radius,c){
      const root=at(x,y,z);
      for(let j=0;j<count;j++){
        const a=j*2.4+v.x1;
        let m=M.rotY(root,a);
        m=M.translate(m,0,4*p*k*(.4+j%3*.36),(.4+.6*burst)*radius*(.61+.19*(j%3)));
        m=M.rotX(m,.36+p*2);
        r.draw(r.mCrystal,M.scale(m,.12,.25+.09*(j%3),.12),color(c),.48,k);
      }
    }
    switch(v.et){
      case 'fire_shot':{
        const d=norm(v.x2-v.x1,v.y2-v.y1);
        const s=.56*k+.14;
        const m=M.translate(base,0,1,1.24);
        r.draw(r.mCrystal,M.scale(m,s,s,1.45*s),color(amber),.64,.82*k);
        shards(v.x1+1.24*d[0],1,v.y1+1.24*d[1],5,.61,gold);
        break;
      }
      case 'melee_hit':{
        const arc=M.rotZ(M.rotY(M.translate(base,0,1.04,.11),.92-1.63*burst),-.32);
        r.draw(r.mSlash,M.scale(arc,2.19,.58,2.26),color(amber),.46,k*.65);
        r.draw(r.mSlash,M.scale(arc,2.25,.48,2.39),color(gold),.53,k*.47);
        shards(v.x2,1,v.y2,4,.84,gold);
        break;
      }
      case 'water_spray':{
        const reach=min(1,.32+p*3.7);
        for(let j=0;j<v.rays.length;j++){
          const {theta,length}=v.rays[j];
          if(length<.3)continue;
          const m=M.rotY(base,theta), l=reach*length;
          const pulse=(j*.37+p*2.3)%1;
          const h=.57+.19*cos(t*7+j);
          const head=l*(.96+.039*cos(j*7));
          const stream=M.translate(m,0,h,l*(.45+.31*pulse));
          r.draw(r.mBox,M.scale(stream,.046,.058,l*(.59-.27*pulse)),color(frost),.36,.52*k);
          const drop=M.translate(m,0,h+sin(p*PI)*(.74+.46*cos(j*12)),head);
          r.draw(r.mCrystal,M.scale(drop,.17,.19,.42),[.55,.83,1,1],.38,k);
          if(j%2===0){
            const water=M.translate(m,0,.36+.34*sin(pulse*PI),head*(.15+.8*pulse));
            r.draw(r.mCrystal,M.scale(water,.14,.15,.91),[.22,.67,1,1],.41,.82*k);
          }
        }
        break;
      }
      case 'ice_hit':case 'freeze':{
        const rad=v.et==='ice_hit'?2.4:1.03;
        const d=rad*(.32+.68*burst);
        r.draw(r.mRing,M.scale(M.translate(base,0,.11,0),d,.84,d),color(frost),.51,k);
        for(let i=0;i<7;i++){
          let m=M.rotY(base,i*2*PI/7+v.x1);
          m=M.translate(m,0,.21,d*.83);
          m=M.rotX(m,.24+i%3*.12);
          r.draw(r.mCrystal,M.scale(m,.32,(.55+sin(PI*p))*(1+.28*(i%2)),.32),[.49,.86,1,1],.28,k);
        }
        break;
      }
      case 'sprayer_place':case 'net_break':{
        const d=(v.et==='net_break'?2.25:1.16)*burst+.01;
        r.draw(r.mRing,M.scale(M.translate(base,0,.14,0),d,.84,d),color(v.et==='net_break'?fire:frost),.48,k);
        break;
      }
    }
  }
  global.BattleFX={prepare,projectiles,impact,bow,drawFalls};
})(window);
