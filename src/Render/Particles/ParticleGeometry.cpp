#include "ParticleMath.h"

namespace War3Map::Render::Particles {
namespace {
std::array<float,4> Tint(const Emitter& e,float life,float& scale,float& phase,bool& decay) {
    const float f=std::clamp(life,0.0f,1.0f);decay=f>=e.middle;
    const std::size_t a=decay?1:0,b=a+1;
    phase=decay?(e.middle>=1?1:(f-e.middle)/(1-e.middle)):(e.middle<=0?1:f/e.middle);
    phase=std::clamp(phase,0.0f,1.0f);scale=e.scales[a]+(e.scales[b]-e.scales[a])*phase;
    std::array<float,4> out{};for(std::size_t i=0;i<3;++i)out[i]=e.colors[a][i]+(e.colors[b][i]-e.colors[a][i])*phase;
    out[3]=e.alphas[a]+(e.alphas[b]-e.alphas[a])*phase;return out;
}
std::uint32_t Cell(const Interval& i,float phase) {
    const float q=phase*static_cast<float>(i.repeat);
    const float f=phase>=1?1:q-std::floor(q);
    return i.first+std::min(i.last-i.first,static_cast<std::uint32_t>(f*static_cast<float>(i.last-i.first+1)));
}
void Quad(Geometry& g,const std::array<Vec3,4>& p,const std::array<std::array<float,4>,4>& c,
    std::uint32_t cell,const Emitter& e,std::uint32_t budget,float left=0,float right=1) {
    Require(g.vertices.size()<=budget&&6<=budget-g.vertices.size(),"PARTICLE_VERTEX_BUDGET","粒子动态顶点超过预算。");
    const float u=static_cast<float>(cell%e.columns),v=static_cast<float>(cell/e.columns);
    const auto uv=std::array<std::array<float,2>,4>{{{(u+left)/e.columns,v/e.rows},{(u+right)/e.columns,v/e.rows},
        {(u+right)/e.columns,(v+1)/e.rows},{(u+left)/e.columns,(v+1)/e.rows}}};
    for(const auto i:{0u,1u,2u,0u,2u,3u}){
        Require(Finite(p[i]),"PARTICLE_NUMBER_BUDGET","粒子绘制坐标非有限或超限。");auto color=c[i];
        for(auto& f:color){Require(std::isfinite(f),"PARTICLE_COLOR_INVALID","粒子颜色非有限。");f=std::clamp(f,0.0f,1.0f);}
        g.vertices.push_back({p[i],uv[i],color});
    }
}
}
Result<Geometry> Build(const Asset& a,const State& s,const Timeline& t,const Vec3& eye,const Vec3& up,std::uint32_t maxVertices,
    std::span<const Anchor> currentAnchors,const std::optional<Vec3>& facing) try {
    Require(s.emitters.size()==a.emitters.size()&&maxVertices<=kMaxParticleFrameVertices&&Finite(eye)&&Finite(up)&&(!facing||Finite(*facing)),
        "PARTICLE_GEOMETRY_INPUT","粒子绘制输入无效。");
    // 贴图的右边、上边和朝向镜头的方向（1.27a 6F19D970 的四角坐标表，并用带字贴图进游戏核对过）。
    const auto plane=[&](const Vec3& z){const auto x=Unit(Cross(up,z),{1,0,0});return std::array<Vec3,3>{x,Unit(Cross(z,x),{0,1,0}),z};};
    const auto screen=facing?std::optional(plane(Unit(*facing,{0,0,1}))):std::nullopt;
    Geometry g;const float remainder=static_cast<float>(s.timeMs-s.tickMs)*0.001f;
    std::uint64_t capacity=0;
    for(std::size_t i=0;i<s.emitters.size();++i) capacity+=s.emitters[i].particles.size()*(a.emitters[i].headOrTail==2?12ull:6ull)
        +(s.emitters[i].segments.empty()?0ull:static_cast<std::uint64_t>(s.emitters[i].segments.size()-1)*6);
    g.vertices.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(capacity,maxVertices)));
    g.draws.reserve(a.emitters.size());
    for(std::uint32_t index=0;index<a.emitters.size();++index){
        const auto& e=a.emitters[index];const auto& q=s.emitters[index];const auto first=static_cast<std::uint32_t>(g.vertices.size());
        const bool modelSpace=e.kind==Kind::Particle2&&(e.flags&0x80000u)!=0;
        const Anchor* anchor=nullptr;
        if(modelSpace&&!q.particles.empty()){
            Require(currentAnchors.size()==a.emitters.size(),"PARTICLE_ANCHOR_INVALID","ModelSpace 绘制缺少当前发射器锚点。");
            anchor=&currentAnchors[index];
            Require(Finite(anchor->pivot),"PARTICLE_ANCHOR_INVALID","ModelSpace 绘制 pivot 无效。");
            for(const auto f:anchor->model)Require(std::isfinite(f)&&std::abs(f)<=1e7f,"PARTICLE_ANCHOR_INVALID","ModelSpace 当前节点矩阵无效。");
        }
        const auto toWorld=[&](const Vec3& value,bool point){
            return Transform(t.world,Transform(anchor->model,point?Add(anchor->pivot,value):value,point),point);
        };
        for(const auto& p:q.particles){
            const float age=p.age+remainder;if(age>=p.life||p.life<=0)continue;
            auto center=Add(p.position,Mul(p.velocity,remainder));center[2]-=0.5f*p.gravity*remainder*remainder;
            auto velocity=p.velocity;velocity[2]-=p.gravity*remainder;
            const auto localVelocity=velocity;
            if(modelSpace){center=toWorld(center,true);velocity=toWorld(velocity,false);}
            float scale=1,phase=0;bool decay=false;const auto c=Tint(e,age/p.life,scale,phase,decay);
            auto [x,y,z]=screen?*screen:plane(Unit(Sub(eye,center),{0,0,1}));
            if(e.flags&0x100000u){
                // 1.27a 6F19E1D0：XYQuad 的上边沿速度的 XY 投影，右边是它的顺时针垂线，非固定 X/Y。
                // ModelSpace 状态已折入 +90°，这里不重复旋转；普通粒子直接取世界速度 XY。
                const auto direction=modelSpace?localVelocity:velocity;
                y={direction[0],direction[1],0};x={direction[1],-direction[0],0};
                if(modelSpace){x=toWorld(x,false);y=toWorld(y,false);}
                // 原版只按速度轴作此门限；接近零时两轴保留原值，零 XY 速度产生退化面。
                const auto lengthSquared=Dot(y,y);
                if(lengthSquared>=0x1p-22f){
                    y=Mul(y,1.0f/std::sqrt(lengthSquared));x=Mul(x,1.0f/std::sqrt(Dot(x,x)));
                }
            }
            x=Mul(x,scale);y=Mul(y,scale);
            if(e.headOrTail!=1)Quad(g,{{Add(Sub(center,x),y),Add(Add(center,x),y),Sub(Add(center,x),y),Sub(Sub(center,x),y)}},
                {{c,c,c,c}},Cell(e.intervals[decay?1:0],phase),e,maxVertices);
            // 拖尾：贴图左边在粒子处、右边在尾端，上边在速度的右手侧。
            if(e.headOrTail!=0){const auto end=Sub(center,Mul(velocity,e.tailLength));
                const auto side=Mul(Unit(Cross(Sub(center,end),z),Unit(x,{1,0,0})),scale);
                Quad(g,{{Add(center,side),Add(end,side),Sub(end,side),Sub(center,side)}},{{c,c,c,c}},
                    Cell(e.intervals[decay?3:2],phase),e,maxVertices);}
        }
        if(q.segments.size()>1)for(std::size_t i=1;i<q.segments.size();++i){
            const auto& p=q.segments[i-1];const auto& n=q.segments[i];if(p.age+remainder>=e.life)continue;
            const float dp=0.5f*e.gravity*((p.age+remainder)*(p.age+remainder)-p.age*p.age);
            const float dn=0.5f*e.gravity*((n.age+remainder)*(n.age+remainder)-n.age*n.age);
            // 贴图左边在最新的一段，上边在“下沿”。
            Quad(g,{{Sub(p.below,{0,0,dp}),Sub(n.below,{0,0,dn}),Sub(n.above,{0,0,dn}),Sub(p.above,{0,0,dp})}},
                {{p.color,n.color,n.color,p.color}},n.cell,e,maxVertices,
                std::clamp((p.age+remainder)/e.life,0.0f,1.0f),std::clamp((n.age+remainder)/e.life,0.0f,1.0f));
        }
        const auto count=static_cast<std::uint32_t>(g.vertices.size())-first;if(count)g.draws.push_back({first,count,index,e.filter});
    }
    return Result<Geometry>::Success(std::move(g));
}catch(const Error& e){return Result<Geometry>::Failure("Render.Particles",e.code,e.what());}
catch(const std::bad_alloc&){return Result<Geometry>::Failure("Render.Particles","PARTICLE_ALLOCATION","粒子绘制缓冲分配失败。");}
} // namespace War3Map::Render::Particles
