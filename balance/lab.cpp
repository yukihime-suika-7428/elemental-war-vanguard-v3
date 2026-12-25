#include "engine.hpp"
#include "hidden_maps.hpp"
#include "strong.hpp"
#include <iostream>
#include <memory>
#include <map>
using namespace std;
using namespace elemwar;
// Scout, melee, fire, ice, water. No contestant code.
const map<string,array<int,5>> lists={
 {"M",{0,50,0,0,0}},{"R",{0,0,18,16,16}},{"K",{4,0,6,31,9}},{"G",{0,0,10,30,10}},
 {"S",{50,0,0,0,0}},{"F",{0,0,50,0,0}},{"I",{0,0,0,50,0}},{"W",{0,0,0,0,50}},
 {"M48",{2,48,0,0,0}},{"M40",{2,40,2,4,2}},{"M30",{3,30,4,9,4}},{"M25",{3,25,6,11,5}},
 {"B",{6,12,12,10,10}},{"V",{6,18,10,8,8}},{"Z",{6,8,16,11,9}},{"T",{4,16,5,10,15}},{"C",{4,10,6,22,8}},
 {"D",{4,5,10,22,9}},{"O",{4,1,10,26,9}},{"Q",{0,30,0,20,0}},{"P",{20,30,0,0,0}}
};
class Pilot : public IBot {
 Roster group; int mode;
 unique_ptr<IBot> base;
public:
 Pilot(string a,int f):group{lists.at(a)},mode(f){
  if(f==0)base=make_unique<ArchetypeBot>("field",group,1.f,true);
  else base=make_unique<StrongSparringBot>();
 }
 string name()const override{return "benchmark";}
 Roster choose_roster(const MapData&,int)override{return group;}
 vector<UnitCmd> decide(const MapData&m,const TeamObs&o)override {
  auto cmd=base->decide(m,o);
  if(mode<2)return cmd;
  // Third pilot: aggressively dive on rear targets, preserve finishers, bank
  // the second dash to correct overshoot. Ranged units kite between shots.
  for(size_t i=0;i<cmd.size();++i){
   auto &c=cmd[i]; const auto &u=o.my_units[i];
   if(u.freeze_timer>0 || dist(o.zone_center,u.pos)>o.zone_radius-3)continue;
   const Sighting *near=nullptr,*prey=nullptr;
   float nearest=999.f,best=-1e6f;
   for(const auto&e:u.visible_enemies){
    if(o.tick-e.tick>7 || !has_los(m,u.pos,e.pos))continue;
    float d=dist(u.pos,e.pos);
    if(d<nearest){nearest=d;near=&e;}
    float sc=-d+(e.cls==UnitClass::ICE?4.f:e.cls==UnitClass::WATER?3.f:0.f)+(e.hp<=VANGUARD.damage?3.f:0.f);
    if(sc>best){best=sc;prey=&e;}
   }
   if(!near)continue;
   if(u.cls==UnitClass::MELEE){
    if(c.type==CmdType::PUSH)continue;
    if(nearest<=VANGUARD.range+.3f && u.atk_cd<=1.f){
     c.type=CmdType::ATTACK;c.target_id=near->unit_id;continue;
    }
    float dd=dist(u.pos,prey->pos);
    Vec2 dir=steer_toward(m,u.pos,prey->pos);
    bool dive=(u.dash_cd==0||u.dash_recast_timer>0) && dd>DASH_DISTANCE*.65f && dd<=DASH_DISTANCE*(u.dash_recast_timer>0?1:2)+2;
    c.type=dive?CmdType::DASH:CmdType::MOVE;c.dx=dir.x;c.dy=dir.y;
   }else if(c.type==CmdType::MOVE && nearest<9.f){
    Vec2 away=(u.pos-near->pos).norm();
    Vec2 side{-away.y,away.x};
    Vec2 dir=steer_toward(m,u.pos,u.pos+away*7.f+side*((u.id%2)?2.f:-2.f));
    c.dx=dir.x;c.dy=dir.y;
   }
  }
  return cmd;
 }
};
int main(){
 string id,a,b;int mode,m,seed;
 while(cin>>id>>mode>>m>>seed>>a>>b){
 #ifdef EXPERIMENT
  istringstream in(id);char sep;
  in>>VANGUARD.hp>>sep>>VANGUARD.speed>>sep>>VANGUARD.damage>>sep>>VANGUARD.cd_ticks>>sep>>DASH_DISTANCE>>sep>>PUSH_DISTANCE>>sep>>DASH_COOLDOWN>>sep>>PUSH_COOLDOWN;
  if(!in)return 3;
  iceBlind=4.2f;iceSplash=2.9f;iceCD=21;freeze=12;int reserved=0;
  VANGUARD.vision=11.5f;
  if(in>>sep) {in>>iceBlind>>sep>>iceSplash>>sep>>iceCD>>sep>>freeze>>sep>>reserved;if(!in||reserved!=0)return 6;}
  if(in>>sep) in>>VANGUARD.vision;
 #else
  if(id!="V3")return 4;
 #endif
  auto mp=build_hidden_map(m);
  for(int flip=0;flip<2;flip++){
   auto blue=make_unique<Pilot>(flip?b:a,mode),red=make_unique<Pilot>(flip?a:b,mode);
   Engine g; auto r=g.run_match_on_map(*blue,*red,mp,seed,false,false,0);
   if(g.rosters[flip].counts!=lists.at(a)||g.rosters[1-flip].counts!=lists.at(b))return 5;
   cout<<id<<','<<mode<<','<<m<<','<<seed<<','<<a<<','<<b<<','<<flip<<','<<(r.winner<0?-1:r.winner^flip)<<','<<r.ticks<<','<<(flip?r.alive_red:r.alive_blue)<<','<<(flip?r.alive_blue:r.alive_red)<<','<<r.stats[flip].cliff_kills<<','<<r.stats[1-flip].cliff_kills<<'\n';
  }
 }
}
