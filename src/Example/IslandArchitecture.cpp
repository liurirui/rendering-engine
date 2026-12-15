#include "IslandModel.h"
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>

namespace realtimerenderingengine {
using glm::vec3;

namespace {
glm::mat3 turn(float radians) {
    return glm::mat3(glm::rotate(glm::mat4(1), radians, vec3(0,0,1)));
}

void pennant(IslandModel& m, int metal, int cloth, vec3 p, float height) {
    m.tower(metal,p,.075f,.045f,height,7);
    p.y += height-.1f;
    m.finish(cloth).material.doubleSided = true;
    m.tri(cloth,p,p+vec3(-2.45f,-.2f,.36f),p+vec3(0,-1,0));
    m.tri(cloth,p+vec3(-.12f,-.6f,0),p+vec3(-1.65f,-1.04f,.15f),p+vec3(0,-.95f,0));
}

void coneRoof(IslandModel& m, int roof, int trim, vec3 base, float radius, float height) {
    m.tower(trim,base,radius,radius,.22f,12);
    base.y += .22f;
    m.tower(roof,base,radius,radius*.66f,height*.24f,12);
    base.y += height*.24f;
    m.tower(roof,base,radius*.72f,.05f,height*.76f,12);
}
} // 匿名命名空间

void buildIslandHouse(IslandModel& m, int style) {
    const vec3 roofs[] = {{.61f,.098f,.041f},{.82f,.20f,.065f},{.38f,.052f,.037f},
        {.052f,.165f,.26f},{.08f,.30f,.29f},{.57f,.15f,.082f}};
    const vec3 walls[] = {{.93f,.73f,.49f},{.89f,.85f,.71f},{.73f,.51f,.29f}};
    const int plaster = m.paint("粉灰墙",walls[style%3]);
    const int wood = m.paint("栗木框架",{.134f,.053f,.026f});
    const int trim = m.paint("石灰线脚",{.95f,.80f,.57f});
    const int roof = m.paint("釉瓦",roofs[style%6]);
    const int stone = m.paint("青灰石座",{.32f,.335f,.34f});
    const int pane = m.paint("窗玻璃",{.025f,.105f,.145f},.33f);
    const int lamp = m.paint("暖窗",{1,.47f,.105f},1.35f);
    const int floors = 2 + (style%3 == 1);
    const float h = floors*2.8f+.38f, w = style%2 ? 3.25f : 3.64f, d = 3.13f;
    const float rise = style%3 == 2 ? 2.45f : 3.6f;
    m.box(stone,{0,.48f,0},{2*w,.96f,2*d});
    m.box(plaster,{0,(h+.9f)*.5f,0},{2*w,h-.9f,2*d});
    for (int side : {-1,1}) {
        const float s = float(side);
        m.tri(plaster,{-w*s,h,d*s},{w*s,h,d*s},{0,h+rise,d*s});
        const float angle = std::atan(rise/w);
        const float length = std::sqrt(rise*rise+w*w);
        const auto slope = turn(-s*angle);
        m.box(roof,{s*w*.5f,h+rise*.5f,0},{length+1.04f,.32f,2*d+.94f},slope);
        m.box(wood,{s*(w+.32f),h-.36f,0},{.23f,.3f,2*d+.91f});
        m.detail(.22f);
        for (int edge : {-1,1})
            m.box(trim,{s*w*.5f,h+rise*.5f,(d+.48f)*edge},{length+1.08f,.18f,.095f},slope);
        for (int row=1; row<7; ++row) {
            const float t = row/7.f;
            m.box(roof,{s*(w*t+.103f),h+rise*(1.f-t)+.13f,0},{.11f,.093f,2*d+.91f},slope);
        }
        m.detail(0);
        for (int x : {-1,1}) {
            m.box(wood,{x*(w-.08f),h*.5f,d*s},{.24f,h,.24f});
            m.beam(wood,{0,h+.12f,d*s},{x*w*.8f,h+rise*.19f,d*s},.14f,.17f);
        }
        m.box(wood,{0,h+rise*.44f,d*s},{.18f,rise,.21f});
        for (int floor=0; floor<floors; ++floor) {
            const float y = 1.65f + floor*2.8f;
            for (int column=-1;column<=1;++column) {
                const float x = column*w*.64f;
                if (!floor && !column) {
                    m.box(wood,{0,1.25f,s*(d+.09f)},{1.42f,2.5f,.21f});
                    m.box(lamp,{0,2.12f,s*(d+.21f)},{.86f,.36f,.06f});
                    continue;
                }
                const int glass = (floor+style+side+column+5)%5 ? pane : lamp;
                m.box(wood,{x,y,s*(d+.06f)},{1.28f,1.68f,.17f});
                m.box(glass,{x,y,s*(d+.16f)},{1.02f,1.43f,.08f});
                m.detail(.33f);
                m.box(trim,{x,y-.83f,s*(d+.15f)},{1.44f,.15f,.37f});
                m.box(trim,{x,y,s*(d+.21f)},{.072f,1.42f,.046f});
                m.box(trim,{x,y+.18f,s*(d+.21f)},{1.03f,.072f,.052f});
                m.detail(0);
            }
            for (int z : {-1,1}) {
                m.box(wood,{s*w,y,z*1.52f},{.2f,1.59f,1.28f});
                m.box(pane,{s*(w+.11f),y,z*1.52f},{.07f,1.34f,.97f});
                m.detail(.27f);
                m.box(trim,{s*(w+.16f),y+.15f,z*1.52f},{.05f,.085f,1});
                m.box(wood,{z*w*.33f,y+.12f,s*(d+.04f)},{.14f,2.76f,.11f});
                m.detail(0);
            }
        }
    }
    for (int level=1; level<=floors; ++level)
        m.box(wood,{0,level*2.8f+.2f,0},{2*w+.34f,.22f,2*d+.34f});
    m.box(roof,{0,h+rise+.13f,0},{.43f,.31f,d*2+1.08f});
    const float chimney = style%2 ? -1.76f : 1.8f;
    m.box(stone,{chimney,h+rise-.68f,-1.15f},{.8f,2.91f,.9f});
    m.box(wood,{chimney,h+rise+.77f,-1.15f},{.98f,.24f,1.08f});
    if (style%2 == 0) {
        // 布篷沿街道一面伸出，背街一侧保留后门。
        const auto tilt = glm::mat3(glm::rotate(glm::mat4(1),.31f,vec3(1,0,0)));
        for (int stripe=-4; stripe<=4; ++stripe)
            m.box(stripe%2 ? trim : roof,{stripe*.61f,2.91f,d+.61f},{.61f,.10f,1.48f},tilt);
        for (int side : {-1,1})
            m.box(wood,{side*2.5f,1.36f,d+1.22f},{.11f,2.72f,.11f});
    }
}

void buildIslandMill(IslandModel& m) {
    const int plaster = m.paint("磨坊白灰",{.96f,.82f,.56f});
    const int wood = m.paint("胡桃木",{.15f,.067f,.031f});
    const int roof = m.paint("朱红铜瓦",{.64f,.094f,.043f});
    const int cloth = m.paint("帆布",{1,.94f,.71f},.15f);
    const int brass = m.paint("黄铜箍",{.9f,.43f,.064f},.15f);
    m.tower(plaster,{0,0,0},3.15f,1.93f,12.5f,16);
    for (float y : {1.1f,5.4f,9.8f,12.1f}) {
        const float r = 3.32f-.096f*y;
        m.tower(wood,{0,y,0},r,r,.28f,16);
    }
    m.tower(wood,{0,5.3f,0},3.64f,3.64f,.28f,16);
    for (int i=0;i<16;++i) {
        const float t=glm::two_pi<float>()*i/16;
        vec3 u(std::sin(t),0,std::cos(t));
        m.beam(wood,u*2.65f+vec3(0,4.03f,0),u*3.57f+vec3(0,5.38f,0),.13f,.13f);
        m.box(wood,u*3.45f+vec3(0,6,0),{.12f,1.05f,.12f});
    }
    m.tower(wood,{0,6.44f,0},3.51f,3.51f,.11f,16);
    coneRoof(m,roof,wood,{0,12.51f,0},2.92f,4.3f);
    pennant(m,brass,roof,{0,16.65f,0},2.55f);
    const vec3 hub(0,11.47f,3.84f);
    m.beam(wood,{0,11.47f,1.48f},hub,.52f,.52f);
    for (int i=0; i<4; ++i) {
        const auto axis = turn(.43f+i*glm::half_pi<float>());
        m.box(wood,hub+axis*vec3(0,4,0),{.22f,8.74f,.25f},axis);
        m.box(cloth,hub+axis*vec3(.78f,5.15f,-.03f),{1.35f,6.24f,.09f},axis);
        for (int j=0; j<6; ++j)
            m.box(wood,hub+axis*vec3(.74f,2.1f+1.21f*j,.045f),{1.64f,.09f,.09f},axis);
    }
    m.box(brass,hub,{.95f,.95f,.85f},turn(.43f));
}

void buildIslandGatehouse(IslandModel& m) {
    const int pale = m.paint("石砌外墙",{.73f,.62f,.48f});
    const int ledge = m.paint("石灰压顶",{.92f,.84f,.66f});
    const int roof = m.paint("靛蓝瓦",{.054f,.147f,.248f});
    const int dark = m.paint("箭窗",{.052f,.055f,.063f});
    const int red = m.paint("城旗",{.78f,.055f,.018f});
    const int gold = m.paint("鎏金",{1,.51f,.085f},.15f);
    m.tower(pale,{0,-1.f,0},3.35f,2.87f,10.5f,16);
    for (const float y : {.45f, 5.3f, 8.6f, 9.37f, 12.4f})
        m.tower(ledge,{0,y,0},3.4f,3.4f,.33f,16);
    m.tower(pale,{0,9.6f,0},3.31f,3.3f,2.92f,16);
    for (int i=0;i<8;++i) {
        const float a = glm::two_pi<float>() * i/8;
        const auto rot = glm::mat3(glm::rotate(glm::mat4(1),a,vec3(0,1,0)));
        m.box(dark,rot*vec3(0,10.96f,3.29f),{.68f,1.55f,.13f},rot);
        m.box(ledge,rot*vec3(0,10.14f,3.29f),{.97f,.16f,.36f},rot);
        m.box(dark,rot*vec3(0,7.1f,3.055f),{.29f,1.14f,.14f},rot);
    }
    coneRoof(m,roof,ledge,{0,12.73f,0},3.95f,5.25f);
    pennant(m,gold,red,{0,17.92f,0},2.85f);
    m.box(red,{0,6.5f,3.25f},{1.34f,4.f,.085f});
    m.box(gold,{0,6.5f,3.32f},{.62f,.62f,.065f},turn(.7854f));
}

void buildIslandLantern(IslandModel& m) {
    const int wood = m.paint("灯柱",{.065f,.047f,.042f});
    const int bronze = m.paint("灯铜",{.45f,.24f,.085f});
    const int glass = m.paint("灯芯",{1,.52f,.16f},2.65f);
    m.tower(wood,{0,0,0},.13f,.075f,2.84f,8);
    m.tower(bronze,{0,0,0},.25f,.18f,.41f,8);
    m.tower(bronze,{0,2.81f,0},.32f,.24f,.2f,6);
    m.tower(glass,{0,3.01f,0},.22f,.29f,.58f,6);
    m.tower(wood,{0,3.59f,0},.39f,.04f,.41f,6);
}

} // 命名空间 realtimerenderingengine
