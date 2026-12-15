#include "ViewerScene.h"
#include "IslandModel.h"
#include "OutdoorFoliage.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Scene/Scene.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace realtimerenderingengine {
namespace {
using glm::vec3;
constexpr float shore = 3.5f;
constexpr float hill = 12.5f;
const float pi = glm::pi<float>();

vec3 radial(float angle) { return {std::sin(angle),0,std::cos(angle)}; }

SceneNode* district(Scene& scene, const char* name) {
    auto root = std::make_unique<SceneNode>(name);
    auto* result = root.get();
    if (!scene.attach(std::move(root))) throw std::runtime_error("Cannot attach island district");
    return result;
}

void placeLight(Scene& scene, SceneNode* parent, const std::string& name, vec3 p, const SceneLight& light) {
    auto node = std::make_unique<SceneNode>(name);
    node->getTransform().setLocalPosition(p);
    node->setLight(light);
    if (!scene.attach(std::move(node), parent)) throw std::runtime_error("Cannot attach island light");
}

// 远山使用三圈连续山脊，顶线错开。由远及近逐渐加深蓝绿，保留湖底的实际几何深度。
void landscape(Scene& scene, AssetManager& assets) {
    auto* root = district(scene,"湖区 · 天际与山脉");
    IslandModel sky;
    const int blue = sky.paint("日照天空",{.1f,.5f,.9f});
    sky.finish(blue).shader.defines = {"MATERIAL_OUTDOOR_SKY"};
    sky.finish(blue).material.doubleSided = true;
    sky.box(blue,{0,0,0},{1030,1030,1030});
    sky.upload(assets,"sky");
    sky.place(scene,"晴空",{},0,1,false,root);

    IslandModel mountains;
    const int bed = mountains.paint("湖床",{.055f,.24f,.24f});
    mountains.box(bed,{0,-7.2f,0},{850,1,850});
    for (int ring=0; ring<3; ++ring) {
        const float radius = 386.f-78.f*ring;
        const vec3 haze[] = {{.32f,.55f,.74f},{.155f,.39f,.5f},{.072f,.267f,.225f}};
        const vec3 caps[] = {{.72f,.84f,.91f},{.31f,.52f,.55f},{.22f,.416f,.223f}};
        const int low = mountains.paint(("山麓"+std::to_string(ring)).c_str(),haze[ring],.28f);
        const int high = mountains.paint(("迎光山脊"+std::to_string(ring)).c_str(),caps[ring],.28f);
        const auto ridge = [=](int index, float t) {
            const float a = (index%144)*2*pi/144.f;
            const float h = 65.f-20.f*ring + (20.f-5.f*ring)*std::sin(7*a+ring*1.8f)
                + 7.f*std::cos(16*a-ring) + 4.f*std::cos(45*a+ring);
            return radial(a+.021f*t)* (radius + 22.f*std::cos(a*5+ring) + 54*t) +
                vec3(0,-7.f+t*h,0);
        };
        for (int i=0;i<144;++i) {
            const float a = .8f + .09f*std::sin(63.f*i);
            const float b = .8f + .09f*std::sin(63.f*((i+1)%144));
            mountains.quad(low,ridge(i+1,0),ridge(i,0),ridge(i,a),ridge(i+1,b));
            mountains.quad(high,ridge(i+1,b),ridge(i,a),ridge(i,1),ridge(i+1,1));
        }
    }
    mountains.upload(assets,"ranges");
    mountains.place(scene,"叠岭与湖床",{},0,1,false,root);

    IslandModel water;
    const int lake = water.paint("翡翠湖水",{.018f,.455f,.64f});
    auto& surface = water.finish(lake);
    surface.shader.defines = {"MATERIAL_LAKE"};
    surface.material.alphaMode = MaterialAlphaMode::Blend;
    surface.material.opacity = 1.f;
    surface.material.transmission = .57f;
    surface.material.transmissionThickness = .36f;
    surface.material.refractiveIndex = 1.333f;
    surface.material.transmissionAbsorption = {.55f,.1f,.035f};
    surface.material.roughness = .21f;
    surface.material.doubleSided = true;
    water.quad(lake,{-410,0,410},{410,0,410},{410,0,-410},{-410,0,-410});
    water.upload(assets,"lake");
    water.place(scene,"碧风湖 · 水面",{},0,1,false,root);
}

void buildGround(IslandModel& m) {
    const int grass = m.paint("草坡",{.26f,.49f,.087f});
    const int turf = m.paint("向阳坡",{.43f,.61f,.125f});
    const int rock = m.paint("岸岩",{.31f,.30f,.245f});
    const int rock2 = m.paint("岩脊",{.47f,.447f,.347f});
    const int sand = m.paint("岸沙",{.8f,.665f,.39f});
    const int road = m.paint("街道石板",{.635f,.538f,.388f});
    const int steps = m.paint("阶沿白石",{.902f,.793f,.594f});
    const auto edge = [](int i,int level) {
        const float a = (i%112)*2*pi/112.f;
        const float jitter = (std::sin(9*a)+.58f*std::sin(24*a)+.25f*std::sin(43*a));
        const float r[] = {0,1.6f,2.6f,3.7f,6.f,11.f};
        const float y[] = {shore,shore-.32f,1.27f,.37f,-.32f,-7.1f};
        const float offset = r[level] + jitter*(level ? 2.03f : 1.18f);
        return radial(a)*vec3(73.f+offset,0,61.5f+offset) + vec3(0,y[level],0);
    };
    for (int i=0;i<112;++i) {
        m.tri(grass,{0,shore,0},edge(i,0),edge(i+1,0));
        const int color[] = {i%3 ? grass : turf,i%4 ? rock : rock2,rock2,sand,sand};
        for (int k=0;k<5;++k)
            m.quad(color[k],edge(i,k+1),edge(i+1,k+1),edge(i+1,k),edge(i,k));
    }

    // 道路与前后两级平台相接，中轴从桥头经喷泉到钟堂门前。
    m.box(road,{0,shore-.075f,24.f},{10,.2f,77});
    for (float x : {-26.f,26.f}) m.box(road,{x,shore-.075f,4},{5,.185f,76});
    for (float z : {-11.f,12.f,35.f}) {
        const float width = z>30 ? 89.f : 112.f;
        m.box(road,{0,shore-.066f,z},{width,.15f,5.6f});
    }
    for (float x : {-4.79f,4.79f}) m.box(steps,{x,shore+.043f,33},{.3f,.08f,56});
    for (int i=0;i<25;++i)
        m.box(steps,{0,shore+.027f,15.5f+i*1.84f},{9.42f,.012f,.06f});
    m.tower(steps,{0,shore,5},14.35f,14.35f,.05f,36);
    m.tower(road,{0,shore+.05f,5},13.68f,13.68f,.02f,36);
    m.box(rock2,{0,(hill+shore)*.5f,-30},{59,hill-shore,29});
    m.box(steps,{0,hill-.35f,-30},{60,.7f,29.8f});
    m.box(road,{0,hill+.02f,-30},{57,.05f,28});
    for (int i=-4;i<=4;++i) {
        if (i==0) continue;
        m.box(rock,{i*6.95f,shore+4.3f,-15.4f},{1.48f,8.7f,1.2f});
        m.box(steps,{i*6.95f,hill-.75f,-15.35f},{1.96f,.48f,1.38f});
    }
    for (int i=0;i<30;++i) {
        const float h = .3f*(i+1);
        m.box(steps,{0,shore+h*.5f,-3.6f-.402f*i},{10.35f,h,.425f});
    }
    for (float x : {-5.28f,5.28f})
        m.beam(rock2,{x,shore+.38f,-3.4f},{x,hill+.38f,-15.52f},.49f,.61f);
}

void buildWalls(IslandModel& m) {
    const int brick = m.paint("城砖",{.60f,.526f,.435f});
    const int foot = m.paint("城墙基座",{.38f,.36f,.335f});
    const int trim = m.paint("压顶石",{.858f,.755f,.6f});
    // 第一段和末段之间留出南城门，弧段按实际弦长接合。
    const auto at = [](float i) {
        const float angle = i*2*pi/48.f;
        return radial(angle)*vec3(64,0,52);
    };
    for (int i=1;i<47;++i) {
        const auto p = at(float(i)), q = at(float(i+1)), axis = glm::normalize(q-p);
        const auto mid = (p+q)*.5f;
        const glm::mat3 rot(axis,vec3(0,1,0),glm::cross(axis,vec3(0,1,0)));
        const float len = glm::length(q-p)+.21f;
        m.box(foot,mid+vec3(0,.7f,0),{len,1.45f,3.1f},rot);
        m.box(brick,mid+vec3(0,3.18f,0),{len,4.1f,2.42f},rot);
        m.box(trim,mid+vec3(0,5.26f,0),{len,.39f,2.85f},rot);
        for (int j=0;j<4;++j)
            m.box(trim,mid+axis*((j-1.5f)*len*.25f)+rot[2]*.97f+vec3(0,5.93f,0),{len*.154f,1,.66f},rot);
        m.box(foot,p+vec3(0,2.53f,0)+rot[2]*1.13f,{.91f,5.05f,.85f},rot);
    }
    m.box(brick,{0,8.17f,51.64f},{14.8f,3.42f,3.1f});
    m.box(trim,{0,9.93f,51.64f},{15.2f,.38f,3.46f});
    for (int i=-4;i<=4;++i) m.box(trim,{i*1.48f,10.51f,52.62f},{.81f,.94f,.96f});
    for (int s : {-1,1}) {
        m.box(foot,{s*5.f,3.23f,51.64f},{2.32f,6.46f,3.08f});
        m.beam(trim,{s*3.85f,4.36f,51.65f},{s*1.72f,6.6f,51.65f},.52f,3.36f);
    }
    m.box(trim,{0,6.54f,53.27f},{4.26f,.44f,.42f});
    m.box(foot,{0,8.21f,53.28f},{3.6f,1.94f,.32f});
    const int gild = m.paint("城门星徽",{1,.51f,.064f},.34f);
    for (int i=0;i<4;++i) {
        const float a = pi*i/4;
        const vec3 u(std::cos(a),std::sin(a),0);
        m.beam(gild,vec3(0,8.2f,53.52f)-u*.85f,vec3(0,8.2f,53.52f)+u*.85f,.14f,.15f);
    }
}

void bridge(IslandModel& m) {
    const int masonry = m.paint("拱桥砂岩",{.673f,.544f,.389f});
    const int stone = m.paint("桥缘浅石",{.94f,.825f,.629f});
    const int paved = m.paint("桥面铺石",{.6f,.51f,.376f});
    m.box(paved,{0,3.22f,0},{8.8f,.61f,54});
    // 五孔连续拱券，下缘采用半椭圆。桥两侧均有实际穿透的孔洞。
    for (int i=-2;i<=2;++i) {
        const float z = i*10.8f;
        m.box(masonry,{0,-.82f,z-5.4f},{9.06f,3.12f,1.86f});
        for (int side : {-1,1}) {
            m.tower(stone,{4.33f*side,-1.f,z-5.4f},1.13f,.81f,4.55f,8);
            m.box(stone,{4.16f*side,3.99f,z},{.43f,.9f,10.79f});
            m.box(masonry,{4.16f*side,4.53f,z},{.6f,.18f,10.79f});
            m.box(stone,{4.16f*side,4.24f,z-5.4f},{.84f,1.51f,.83f});
        }
        for (int j=0;j<14;++j) {
            const auto point = [&](int index,float x) {
                const float a = index*pi/14;
                return vec3(x,.3f+2.34f*std::sin(a),z-4.59f*std::cos(a));
            };
            for (float x : {-4.29f,4.29f}) {
                const auto p = point(x>0 ? j+1 : j,x);
                const auto q = point(x>0 ? j : j+1,x);
                m.quad(masonry,p,q,{x,3.15f,q.z},{x,3.15f,p.z});
                m.beam(stone,p,q,.18f,.22f);
            }
            m.quad(masonry,point(j,-4.29f),point(j,4.29f),point(j+1,4.29f),point(j+1,-4.29f));
        }
    }
    for (int i=-22;i<=22;++i) m.box(stone,{0,3.531f,1.18f*i},{8.1f,.01f,.042f});
}

void plaza(IslandModel& m) {
    const int stone = m.paint("喷泉白石",{.9f,.8f,.61f});
    const int brass = m.paint("日晷铜饰",{.85f,.44f,.095f},.19f);
    const int blue = m.paint("泉水",{.038f,.55f,.74f},.22f);
    m.tower(stone,{0,0,0},3.6f,3.6f,.48f,24);
    m.tower(blue,{0,.48f,0},3.21f,3.21f,.04f,24);
    m.tower(stone,{0,.5f,0},1.18f,.53f,1.66f,12);
    m.tower(stone,{0,2.16f,0},.53f,1.83f,.56f,16);
    m.tower(blue,{0,2.72f,0},1.66f,1.66f,.05f,16);
    m.tower(stone,{0,2.77f,0},.47f,.29f,1.17f,12);
    m.tower(brass,{0,3.94f,0},.38f,.38f,.21f,12);
    for (int i=0;i<12;++i) {
        const auto dir = radial(pi*i/6);
        for (int j=0;j<7;++j) {
            const auto point = [&](float t) { return dir*(1.56f+.98f*t)+vec3(0,2.79f+.35f*t-2.65f*t*t,0); };
            m.beam(blue,point(j/7.f),point((j+1)/7.f),.073f,.073f);
        }
    }
    const vec3 center(0,5.51f,0);
    for (int ring=0;ring<2;++ring) {
        const vec3 side = ring ? vec3(.6f,0,.8f) : vec3(.92f,0,-.39f);
        const auto rim = [&](float a) { return center+1.4f*(side*std::sin(a)+vec3(0,std::cos(a),0)); };
        for (int i=0;i<32;++i) m.beam(brass,rim(pi*i/16),rim(pi*(i+1)/16),.11f,.11f);
    }
    m.tower(brass,center-vec3(0,.83f,0),.04f,.54f,.82f,8);
    m.tower(brass,center,.54f,.04f,.82f,8);
}

void homes(Scene& scene, AssetManager& assets) {
    std::array<IslandModel,6> templates;
    for (int i=0;i<6;++i) {
        buildIslandHouse(templates[i],i);
        templates[i].upload(assets,"house-"+std::to_string(i));
    }
    // 以门面朝向道路为先，给广场、磨坊和高地留出轮廓空间。
    int index = 0;
    for (int side : {-1,1}) {
        auto* group = district(scene,side<0 ? "西街 · 工坊" : "东街 · 商铺");
        const auto house = [&](float x, float z, float yaw, float scale=1.f) {
            const int i = ++index;
            templates[(i*5+i/4)%6].place(scene,"街屋 "+std::to_string(i), {x*side,shore,z},
                (yaw+float(i%3-1)*2.f)*side,scale,true,group);
        };
        for (float z : {19.f,28.f,41.f}) {
            house(10.5f,z,-90.f);
            house(20.1f,z,90.f,.95f);
        }
        for (float z : {-6.f,3.f}) house(19.7f,z,90.f);
        for (float z : {-27.f,-18.5f,-5.f,4.1f,18.6f,27.6f}) {
            house(32.f,z,-90.f);
            if (z>-23 && z<21) house(41.f,z, z<0 ? 0.f : 180.f,.9f);
        }
        house(49.8f,-6.1f,0,.83f);
        house(50.1f,3.2f,180,.89f);
        house(49.2f,18.6f,180,.86f);
    }
}

void gardens(Scene& scene, AssetManager& assets) {
    OutdoorFoliage plants;
    auto* group = district(scene,"花园 · 松林与河岸");
    int index = 0;
    const auto plant = [&](OutdoorPlant type, vec3 base, float scale) {
        auto* node = plants.add(scene,assets,type,base,scale,float(index)*2.39996f);
        if (!node || !scene.reparent(node,group)) throw std::runtime_error("Cannot attach island plant");
        const char* kind = type == OutdoorPlant::Grass ? "草丛 " : type == OutdoorPlant::Pine ? "塔松 " : "榆树 ";
        node->SetName(kind+std::to_string(++index));
    };
    for (int i=0;i<96;++i) {
        const auto d = radial(2*pi*i/96.f);
        const vec3 p = d*vec3(68.f+1.6f*std::cos(i*15.f),0,56.5f)+vec3(0,shore,0);
        if (std::abs(p.x) < 6 && p.z > 0) continue;
        if (i%3) plant(i%4 ? OutdoorPlant::Deciduous : OutdoorPlant::Pine,p,.75f+.39f*std::sin(i*32.f));
        plant(OutdoorPlant::Grass,p+d*1.91f,1.6f+.5f*std::cos(float(i)));
    }
    for (int s : {-1,1}) {
        for (float z : {-1.f,5.f,11.f}) plant(OutdoorPlant::Deciduous,{s*14.2f,shore,z},1.31f);
        for (float z : {-41.f,-35.f,-29.f,-23.f,-18.5f})
            plant(OutdoorPlant::Pine,{s*25.f,hill,z},1.37f+.2f*std::sin(z));
        for (float x : {8.5f,14.f,19.f,24.f}) plant(OutdoorPlant::Pine,{x*s,shore,-12.5f},1.07f);
        for (int i=0;i<14;++i) {
            const auto p = radial((.62f+.143f*i)*s)*vec3(56.f,0,45.f)+vec3(0,shore,0);
            if (std::abs(p.z) > 14.f) plant(OutdoorPlant::Deciduous,p,.9f+.2f*std::sin(1.6f*i));
        }
        for (float z : {16.f,23.f,32.f,37.f,44.f}) plant(OutdoorPlant::Grass,{6.3f*s,shore,z},1.3f);
    }
}

// 沿湖码头从岸上向外逐级降低。船、码头和每一座街灯都有独立的编辑节点。
void harbor(Scene& scene, AssetManager& assets) {
    auto* group = district(scene,"帆港 · 东岸码头");
    IslandModel pier;
    const int boards = pier.paint("木栈道",{.44f,.213f,.077f});
    const int posts = pier.paint("黑松桩",{.115f,.055f,.025f});
    const int trim = pier.paint("缆绳",{.86f,.64f,.31f});
    for (int i=0;i<41;++i) {
        const float y=3.52f-(std::min)(i,14)*.17f;
        pier.box(boards,{0,y-.17f,i*.53f},{4.35f,.34f,.52f});
        if (i%5==0) {
            for (float x : {-1.91f,1.91f}) {
                pier.tower(posts,{x,-1.f,i*.53f},.18f,.16f,y+1.71f,8);
                pier.tower(trim,{x,y+.44f,i*.53f},.18f,.18f,.12f,8);
            }
        }
    }
    for (int i=-15;i<=15;++i) {
        pier.box(boards,{.52f*i,.97f,21.61f},{.51f,.34f,3.88f});
        if (i%5==0)
            for (float z : {20.08f,23.13f})
                pier.tower(posts,{.52f*i,-1,z},.22f,.15f,2.87f,8);
    }
    pier.upload(assets,"pier");
    pier.place(scene,"东岸栈桥",{43,0,46},32,1,true,group);
    pier.place(scene,"西岸栈桥",{-44,0,45},-38,.99f,true,group);

    IslandModel ship;
    const int keel = ship.paint("栗木船身",{.20f,.071f,.022f});
    const int wood = ship.paint("船舷",{.63f,.253f,.065f});
    const int ribbon = ship.paint("红帆饰边",{.86f,.11f,.046f});
    const int cloth = ship.paint("船帆",{1,.883f,.633f},.08f);
    ship.finish(cloth).material.doubleSided = true;
    ship.finish(ribbon).material.doubleSided = true;
    const auto hull = [](int index, float t) {
        const float a = pi*index/12.f;
        return vec3((3.4f+.85f*t)*std::cos(a),-.21f+t*(.98f+.36f*std::pow(std::abs(std::cos(a)),6.f)),
            (.91f+.58f*t)*std::sin(a));
    };
    for (int i=0;i<24;++i) {
        ship.quad(keel,hull(i+1,0),hull(i,0),hull(i,1),hull(i+1,1));
        ship.tri(wood,{0,.77f,0},hull(i+1,1),hull(i,1));
        ship.beam(wood,hull(i,1),hull(i+1,1),.12f,.15f);
    }
    ship.tower(keel,{0,.72f,0},.096f,.048f,7.34f,8);
    ship.tri(ribbon,{0,8,0},{-1.64f,7.75f,.2f},{0,7.44f,0});
    ship.beam(keel,{-3.45f,1.41f,0},{3.51f,1.41f,0},.11f,.12f);
    for (int s : {-1,1}) {
        const auto sail = [s](int j,float u) {
            const float t=j/10.f;
            const float w = (s<0 ? 3.58f : 2.97f)*(1-t);
            return vec3(s*(.14f+w*u),1.56f+(s<0 ? 5.95f : 4.55f)*t,
                .51f*std::sin(pi*u)*std::sqrt(1-t)+.12f*s*u);
        };
        for (int j=0;j<10;++j)
            for (int u=0;u<4;++u) {
                const float x = u*.25f;
                ship.quad(j==1 ? ribbon : cloth,sail(j,x),sail(j,x+.25f),sail(j+1,x+.25f),sail(j+1,x));
            }
    }
    ship.upload(assets,"sloop");
    ship.place(scene,"红带帆船",{52,0,69},-23,1.11f,true,group);
    ship.place(scene,"返航小艇",{34,0,81},34,.76f,true,group);
    ship.place(scene,"西港帆船",{-61,0,68},-19,1,true,group);
    ship.place(scene,"湖上白帆",{101,0,-8},29,1.34f,true,group);
    ship.place(scene,"远行帆船",{-102,0,-56},-33,1.45f,true,group);
}

void market(Scene& scene, AssetManager& assets) {
    IslandModel street;
    const int wood = street.paint("支架",{.166f,.069f,.022f});
    const int brass = street.paint("包边",{.78f,.39f,.07f});
    const int jade = street.paint("蓝绿店招",{.018f,.19f,.189f});
    const int cloth = street.paint("遮阳布",{.926f,.733f,.444f});
    const int tile = street.paint("广场铺砖",{.475f,.375f,.271f});
    const int ruby = street.paint("灯笼果",{.83f,.107f,.027f});
    const int gold = street.paint("柑橘",{.97f,.452f,.035f});
    for (int side : {-1,1}) {
        const float x = 5.71f*side;
        for (float z : {18.f,27.f}) {
            street.box(wood,{x+side*.48f,3.88f,z},{2.32f,.132f,.12f});
            street.box(brass,{x,3.17f,z},{1.14f,1.25f,.16f});
            street.box(jade,{x,3.17f,z},{.99f,1.07f,.19f});
            const auto arc = [](float angle) { return vec3(std::cos(angle),std::sin(angle),0); };
            const vec3 center(x,3.17f,z+.13f);
            for (int i=0;i<6;++i) street.beam(cloth,center,center+.376f*arc(i*pi/3),.074f,.07f);
        }
        for (int i=0;i<22;++i) {
            const float z = 14.5f+i*1.38f;
            for (int j=0;j<2;++j)
                street.box(tile,{side*(3.36f+.84f*j),.05f,z+.56f*j},{.815f,.023f,1.338f});
        }
        const float stall = side<0 ? 25.6f : 20.f;
        for (int t : {-1,1}) {
            street.box(wood,{x,1.2f,stall+t*1.75f},{.13f,2.4f,.13f});
            street.box(wood,{x+side*.84f,1.32f,stall+t*1.75f},{.13f,2.64f,.13f});
        }
        street.box(wood,{x,.54f,stall},{1.47f,1.02f,3.61f});
        street.box(brass,{x,1.04f,stall},{1.52f,.14f,3.68f});
        const auto tilt = glm::mat3(glm::rotate(glm::mat4(1),.21f*side,vec3(0,0,1)));
        for (int i=-4;i<=4;++i)
            street.box(i%2 ? cloth : jade,{x,2.48f,stall+i*.459f},{2.33f,.12f,.46f},tilt);
        for (int i=-6;i<=6;++i)
            for (int j=-1;j<=1;++j)
                street.tower(i<1 ? ruby : gold,{x+j*.34f,1.08f,stall+i*.242f},.125f,.083f,.205f,6);
    }
    street.upload(assets,"market");
    street.place(scene,"两侧市集与招牌",{0,shore,0});
}

void addEveningSun(Scene& scene, vec3 direction, vec3 color, float intensity) {
    SceneLight sun;
    sun.type = LightType::Direction;
    sun.direction = glm::normalize(direction);
    sun.color = color;
    sun.intensity = intensity;
    sun.castShadows = true;
    sun.directionalShadow.width = sun.directionalShadow.height = 2048;
    sun.directionalShadow.cascadeCount = 3;
    sun.directionalShadow.splitLambda = .37f;
    sun.directionalShadow.maxDistance = 265.f;
    placeLight(scene,nullptr,"斜阳 · 主光",{-15,48,24},sun);
}

void lightStreet(Scene& scene, AssetManager& assets) {
    addEveningSun(scene, {.57f,-.79f,-.45f}, {1,.877f,.693f}, 3.65f);

    IslandModel lantern;
    buildIslandLantern(lantern);
    lantern.upload(assets,"lantern");
    auto* row = district(scene,"港道 · 路灯");
    int index = 0;
    for (float z : {8.f,17.f,31.f,44.f,62.8f,73.6f,84.4f,95.2f,106.f}) {
        for (int s : {-1,1}) {
            const vec3 foot(s*(z<12 ? 9.f : z<52 ? 4.48f : 3.81f),shore,z);
            const auto key = std::to_string(++index);
            lantern.place(scene,"铜灯柱 "+key,foot,0,.91f,true,row);
            SceneLight lamp;
            lamp.color = {1,.49f,.13f};
            lamp.intensity = 5.2f;
            lamp.range = 6.6f;
            lamp.attenuationModel = LocalLightAttenuationModel::InverseSquare;
            placeLight(scene,nullptr,"琥珀灯光 "+key,foot+vec3(0,3.05f,0),lamp);
        }
    }
}
} // 匿名命名空间

void addHarborEnvironment(Scene& scene, AssetManager& assets) {
    // 城区是项目中的外部模型实例。水与天空走引擎材质，植被保留分级几何和随时间变化的姿态。
    landscape(scene, assets);
    scene.setEnvironmentHdrPath("resources/objects/windtide/HarborSky.hdr");
    addEveningSun(scene, {-.62f,-.86f,-.54f}, {1.f,.841f,.662f}, 5.75f);
    SceneLight lamp;
    lamp.color = {1.f,.445f,.105f};
    lamp.intensity = 8.4f;
    lamp.range = 7.5f;
    lamp.attenuationModel = LocalLightAttenuationModel::InverseSquare;
    int index = 0;
    for (float z : {10.f,20.f,29.f,42.f,61.f,72.f,83.f,94.f,105.f}) {
        const float offset = z <= 20 ? 9.5f : z <= 42 ? 4.48f : 3.81f;
        for (int sign : {-1,1})
            placeLight(scene, nullptr, "琥珀灯光 " + std::to_string(++index), {16 + sign*offset,6.59f,z}, lamp);
    }

    OutdoorFoliage plants;
    auto* group = district(scene, "岸林与高地花园");
    int count = 0;
    const auto grove = [&](vec3 origin, vec3 step, int trees, float size) {
        for (int i = 0; i < trees; ++i) {
            const float turn = count*2.39996f;
            const auto base = origin + float(i)*step + .76f*radial(turn);
            const auto kind = i%3 ? OutdoorPlant::Deciduous : OutdoorPlant::Pine;
            auto* node = plants.add(scene, assets, kind, base, size*(1.f+.24f*std::sin(turn)), turn);
            if (!node || !scene.reparent(node, group)) throw std::runtime_error("Could not attach harbor tree");
            node->SetName("岸树 " + std::to_string(++count));
        }
    };
    grove({-73,3.5f,-21}, {1,0,3.85f}, 7, 1.4f);
    grove({-59,3.5f,19}, {3.4f,0,1.9f}, 6, 1.1f);
    grove({-14,3.5f,40}, {3.3f,0,1.65f}, 7, 1.14f);
    grove({2,3.5f,54}, {1.85f,0,1.42f}, 4, .93f);
    grove({30,3.5f,56}, {3.3f,0,-1.9f}, 9, 1.02f);
    grove({58,3.5f,40}, {.4f,0,-3.5f}, 6, .88f);
    grove({69,3.5f,-2}, {.8f,0,-3.06f}, 5, 1.23f);
    grove({-51,11,-5}, {2.52f,0,.8f}, 4, 1.08f);
    grove({-35,11,-15}, {2.6f,0,0}, 4, 1.14f);
    grove({-16,11,-16}, {3,0,0}, 5, 1.07f);
    grove({-38,21,-24}, {2.3f,0,-.52f}, 4, 1.12f);
    grove({-14,21,-25}, {2.3f,0,-1}, 4, 1.15f);
    grove({-46,3.5f,-57}, {4.4f,0,-1.8f}, 6, 1.28f);
}

void addViewerIsland(Scene& scene, AssetManager& assets) {
    landscape(scene,assets);
    IslandModel base, walls, road, cathedral, mill, towers, fountain;
    buildGround(base);
    base.upload(assets,"terraces");
    base.place(scene,"岛岸与阶梯街道",{});
    bridge(road);
    road.upload(assets,"bridge");
    road.place(scene,"五拱长桥",{0,0,86});
    buildWalls(walls);
    walls.upload(assets,"walls");
    auto* fort = district(scene,"城防 · 环墙与望楼");
    walls.place(scene,"环形城墙",{0,shore,0},0,1,true,fort);
    buildIslandGatehouse(towers);
    towers.upload(assets,"watch");
    for (int i : {1,6,12,18,24,30,36,42,47}) {
        const auto p = radial(2*pi*i/48.f)*vec3(64,0,52) + vec3(0,shore,0);
        towers.place(scene,"城楼 "+std::to_string(i),p,i*7.5f,i==1||i==47 ? 1.f : .81f,true,fort);
    }
    buildIslandBasilica(cathedral);
    cathedral.upload(assets,"basilica");
    cathedral.place(scene,"晨钟堂",{0,hill+.05f,-31.5f});
    buildIslandMill(mill);
    mill.upload(assets,"mill");
    mill.place(scene,"西风磨坊",{-43,shore,-23},24,1.47f);
    mill.place(scene,"港湾磨坊",{39,shore,27.7f},-18,1.12f);
    plaza(fountain);
    fountain.upload(assets,"sun-dial");
    fountain.place(scene,"日晷泉",{0,shore+.07f,5});
    homes(scene,assets);
    gardens(scene,assets);
    harbor(scene,assets);
    market(scene,assets);
    lightStreet(scene,assets);
}

} // 命名空间 realtimerenderingengine
