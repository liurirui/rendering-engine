#include "IslandModel.h"

#include <cmath>
#include <glm/gtc/constants.hpp>

namespace realtimerenderingengine {
namespace {

using glm::vec3;
const float turn = glm::two_pi<float>();

// 立面局部坐标从左到右、从下到上，正深度朝建筑外侧。侧廊与正门共用窗饰和表盘。
struct Wall {
    vec3 origin;
    vec3 right{1, 0, 0};
    vec3 normal() const { return glm::cross(right, vec3(0, 1, 0)); }
    vec3 at(float x, float y, float depth = 0.f) const {
        return origin + x * right + vec3(0, y, 0) + depth * normal();
    }
    Wall moved(float x, float y, float depth = 0.f) const { return {at(x, y, depth), right}; }
};

struct BellHall {
    IslandModel& m;
    const int ivory = m.paint("日照象牙石", {.94f, .838f, .668f});
    const int shell = m.paint("贝白石灰岩", {.76f, .622f, .46f});
    const int shade = m.paint("背光青砂岩", {.32f, .368f, .398f});
    const int dark = m.paint("钟楼深龛", {.015f, .034f, .068f});
    const int indigo = m.paint("靛蓝釉瓦", {.035f, .087f, .212f});
    const int verdigris = m.paint("孔雀铜绿", {.027f, .308f, .322f});
    const int jade = m.paint("晴海琉璃", {.049f, .463f, .446f});
    const int gold = m.paint("鎏金檐线", {.995f, .525f, .095f}, .17f);
    const int sun = m.paint("晨星金箔", {1.f, .771f, .246f}, .5f);
    const int glass = m.paint("湖蓝花窗", {.034f, .285f, .584f}, .28f);
    const int sky = m.paint("天青透光玻璃", {.231f, .79f, .898f}, .55f);
    const int timber = m.paint("红榉木门", {.30f, .079f, .031f});

    void panel(const Wall& w, int paint, float x, float y, float z, float width, float height, float depth) {
        m.box(paint, w.at(x, y, z), {width, height, depth}, glm::mat3(w.right, vec3(0, 1, 0), w.normal()));
    }

    // 立面圆形镶嵌。内径为零时填满，只生成一个朝外的扇面。
    void band(const Wall& w, int paint, float inner, float outer, float depth, int pieces = 32) {
        const auto point = [&](float angle, float r) {
            return w.at(r * std::cos(angle), r * std::sin(angle), depth);
        };
        for (int i = 0; i < pieces; ++i) {
            const float a = turn * i / pieces, b = turn * (i + 1) / pieces;
            if (inner == 0) m.tri(paint, point(a, 0), point(a, outer), point(b, outer));
            else m.quad(paint, point(a, inner), point(a, outer), point(b, outer), point(b, inner));
        }
    }

    // 尖券由左右两段二次曲线合拢，底部切线与立柱连续。
    void arch(const Wall& w, int fill, int frame, float r, float straight, float trim) {
        const float rise = 1.5f * r;
        panel(w, fill, 0, straight / 2, .016f, 2 * r, straight, .032f);
        for (float side : {-1.f, 1.f}) {
            panel(w, frame, side * r, straight / 2, .064f, trim, straight, trim);
            vec3 start = w.at(side * r, straight, .032f);
            for (int j = 1; j <= 6; ++j) {
                const float t = j / 6.f;
                const vec3 end = w.at(side * r * (1 - t * t), straight + rise * t * (1.32f - .32f * t), .032f);
                const auto center = w.at(0, straight, .032f);
                if (side > 0) m.tri(fill, center, start, end);
                else m.tri(fill, center, end, start);
                m.beam(frame, start + .035f * w.normal(), end + .035f * w.normal(), trim, trim);
                start = end;
            }
        }
    }

    void window(const Wall& w, float r, float h) {
        arch(w, dark, ivory, r, h, .15f * r);
        for (float sign : {-1.f, 1.f}) {
            arch(w.moved(.411f * r * sign, .14f, .05f), glass, shade, .32f * r, h - .24f, .078f * r);
            panel(w, sky, .411f * r * sign, h * .65f, .098f, .1f * r, .62f * h, .035f);
        }
        band(w.moved(0, h + .65f * r), gold, 0, .273f * r, .09f, 12);
        band(w.moved(0, h + .65f * r), sky, 0, .197f * r, .104f, 12);
        panel(w, ivory, 0, 0, .1f, 2.35f * r, .16f, .34f);
    }

    void clockFace(const Wall& w, float r) {
        // 深蓝表盘外有一圈浮起的金色日芒，中央两根指针固定在十点十分。
        band(w, shade, 0, 1.12f * r, .03f);
        band(w, ivory, 1.04f * r, 1.1f * r, .045f);
        band(w, gold, .91f * r, 1.04f * r, .065f);
        band(w, dark, 0, .915f * r, .075f);
        band(w, verdigris, .53f * r, .65f * r, .085f);
        band(w, gold, .49f * r, .53f * r, .091f);
        for (int i = 0; i < 12; ++i) {
            const float angle = turn * i / 12;
            const float x = std::cos(angle), y = std::sin(angle);
            const auto dial = [&](float radius, float across, float d) {
                return w.at(r * (radius * x - across * y), r * (radius * y + across * x), d);
            };
            m.beam(i % 3 ? gold : sun, dial(.696f, 0, .15f), dial(.862f, 0, .15f),
                r * (i % 3 ? .042f : .076f), .096f);
            m.tri(gold, dial(.961f, -.064f, .123f), dial(i % 3 ? 1.135f : 1.21f, 0, .123f), dial(.961f, .064f, .123f));
            if (i == 1 || i == 5) {
                const float length = i == 1 ? .77f : .61f;
                m.beam(sun, dial(-.11f, 0, .243f), dial(length, 0, .243f), .058f * r, .105f);
                m.tri(sun, dial(length - .18f, -.071f, .31f), dial(length + .055f, 0, .31f),
                    dial(length - .18f, .071f, .31f));
            }
        }
        band(w, sun, 0, .132f * r, .341f, 16);
        band(w, gold, 0, .068f * r, .351f, 12);
    }

    void rose(const Wall& w, float r) {
        band(w, ivory, 0, r, .04f);
        band(w, gold, 0, r * .914f, .053f);
        band(w, dark, 0, r * .864f, .063f);
        for (int i = 0; i < 8; ++i) {
            const float a = turn * i / 8;
            const auto petal = w.moved(.55f * r * std::cos(a), .55f * r * std::sin(a));
            band(petal, gold, 0, .207f * r, .08f, 12);
            band(petal, i % 2 ? sky : glass, 0, .166f * r, .093f, 12);
        }
        band(w, sun, 0, .31f * r, .091f, 8);
        band(w, sky, 0, .213f * r, .101f, 8);
    }

    // 分层挑檐之间收腰，金色竖脊将各层的弧形轮廓连在一起。
    void spire(vec3 foot, float r, float h, int roof) {
        const auto up = [&](float t) { return foot + vec3(0, t * h, 0); };
        const auto cone = [&](int paint, float lo, float hi, float a, float b) {
            m.tower(paint, up(lo), r * a, r * b, h * (hi - lo), 8);
        };
        cone(gold, 0, .028f, 1.f, 1.f);
        cone(indigo, .028f, .115f, 1.f, .67f);
        cone(roof, .115f, .316f, .67f, .435f);
        cone(gold, .316f, .335f, .47f, .47f);
        cone(dark, .335f, .405f, .367f, .367f);
        cone(gold, .405f, .429f, .52f, .52f);
        cone(roof, .429f, .804f, .52f, .092f);
        cone(gold, .804f, .838f, .112f, .112f);
        cone(sun, .838f, .871f, .112f, .164f);
        cone(sun, .871f, .904f, .164f, .069f);
        cone(gold, .904f, 1, .069f, 0);
        for (int k = 0; k < 8; k += 2) {
            const float a = k * turn / 8;
            const vec3 dir = r * vec3(std::cos(a), 0, std::sin(a));
            m.beam(gold, up(.43f) + .52f * dir, up(.804f) + .092f * dir, r * .034f, r * .034f);
            m.beam(gold, up(.335f) + .367f * dir, up(.405f) + .367f * dir, r * .065f, r * .065f);
        }
    }

    void turret(vec3 base, float r, float wallHeight, float tipHeight, int roof) {
        m.tower(shell, base, .84f * r, .76f * r, wallHeight, 8);
        const vec3 cap = base + vec3(0, wallHeight, 0);
        m.tower(ivory, cap - vec3(0, .35f * r, 0), .79f * r, .974f * r, .35f * r, 8);
        m.tower(gold, cap - vec3(0, 1.92f * r, 0), .84f * r, .84f * r, .09f * r, 8);
        for (int k = 0; k < 8; ++k) {
            const float a = k * turn / 8;
            const vec3 offset = .754f * r * vec3(std::cos(a), 0, std::sin(a));
            m.tower(ivory, cap + offset - vec3(0, 1.86f * r, 0), .087f * r, .062f * r, 1.56f * r, 6);
        }
        spire(cap, r, tipHeight, roof);
    }

    // 山墙向外，屋脊沿局部负 Z 延伸。两块坡面用有厚度的瓦板，避免从塔上俯看时透底。
    void gable(const Wall& front, float half, float rise, float length, int roof) {
        const vec3 top = front.at(0, rise);
        m.tri(shell, front.at(-half, 0), front.at(half, 0), top);
        m.tri(shell, front.at(half, 0, -length), front.at(-half, 0, -length), front.at(0, rise, -length));
        for (float side : {-1.f, 1.f}) {
            const vec3 pitch = glm::normalize(front.right * half - vec3(0, side * rise, 0));
            const auto normal = front.normal();
            m.box(roof, front.at(.5f * side * half, rise / 2, -.5f * length),
                {std::sqrt(half * half + rise * rise) + .56f, .27f, length + .45f},
                glm::mat3(pitch, glm::cross(normal, pitch), normal));
            m.beam(ivory, front.at(side * half, 0, .236f), front.at(0, rise, .236f), .32f, .32f);
            m.beam(gold, front.at(side * half, .15f, .356f), front.at(0, rise + .15f, .356f), .082f, .082f);
        }
        m.beam(gold, front.at(0, rise + .144f, .29f), front.at(0, rise + .144f, -length - .22f), .164f, .164f);
    }

    void nave() {
        m.box(shell, {0, 7.4f, -5.125f}, {11.6f, 14.8f, 14.95f});
        gable({{0, 14.8f, 2.35f}}, 5.96f, 5.4f, 14.95f, indigo);
        const Wall rear{{0, 0, -12.6f}, {-1, 0, 0}};
        rose(rear.moved(0, 10.3f), 3.13f);
        for (float side : {-1.f, 1.f}) {
            m.box(shell, {8.56f * side, 4.04f, -1.875f}, {5.93f, 8.08f, 21.45f});
            m.box(ivory, {8.56f * side, 7.88f, -1.875f}, {6.18f, .36f, 21.69f});
            const vec3 slope = glm::normalize(vec3(6.f, -side * 3.13f, 0));
            m.box(verdigris, {8.56f * side, 9.566f, -1.875f}, {7.01f, .36f, 21.7f},
                glm::mat3(slope, vec3(-slope.y, slope.x, 0), vec3(0, 0, 1)));
            m.box(gold, {11.59f * side, 8.05f, -1.875f}, {.26f, .17f, 21.78f});
            const vec3 along{0, 0, -side};
            for (int i = 0; i < 6; ++i) {
                const float z = -10.81f + i * 3.57f;
                if (i < 4) window({{5.8f * side, 11.47f, z}, along}, .72f, 1.66f);
                if (i == 2 || i == 3) continue;
                window({{11.525f * side, 1.36f, z}, along}, .96f, 4.15f);
                m.beam(jade, {11.58f * side, 8.22f, z}, {5.77f * side, 11.27f, z}, .12f, .12f);
            }
            for (int i = 0; i <= 6; ++i) {
                if (i == 3) continue;
                const float z = -12.32f + i * 3.48f;
                m.box(ivory, {11.737f * side, 3.86f, z}, {1.f, 7.72f, .55f});
                m.box(shade, {11.737f * side, .71f, z}, {1.26f, 1.42f, .89f});
                m.box(gold, {11.737f * side, 7.51f, z}, {1.11f, .19f, .69f});
                spire({11.891f * side, 7.72f, z}, .44f, 2.71f, jade);
            }
            // 横厅高出侧廊，主镜头可以同时看到正面大钟和侧面的放射花窗。
            const Wall transept{{11.99f * side, 0, -1.88f}, along};
            panel(transept, shell, 0, 6.4f, -3.095f, 6.29f, 12.8f, 6.19f);
            gable(transept.moved(0, 12.8f), 3.19f, 4.42f, 6.77f, verdigris);
            rose(transept.moved(0, 10.36f), 2.61f);
            for (int i = -1; i <= 1; ++i)
                window(transept.moved(1.77f * i, 1.19f), .703f, 4.76f);
            spire(transept.at(0, 17.22f, -.29f), .46f, 2.66f, jade);
            window({{side * 10.31f, 1.28f, 8.85f}}, .81f, 4.29f);
            turret({side * 5.12f, 0, -11.05f}, 1.65f, 16.36f, side > 0 ? 7.6f : 11.8f, verdigris);
        }
    }

    void entrance() {
        const Wall front{{0, 0, 10.7f}};
        // 石券逐层前出，门扇和黄铜横带留在券内。踏步最高点与门槛重合。
        for (int step = 0; step < 8; ++step) {
            const float h = .17f * (8 - step);
            panel(front, ivory, 0, h / 2, .32f + step * .61f, 7.18f + .35f * step, h, .62f);
        }
        const auto threshold = front.moved(0, 1.36f);
        arch(threshold.moved(0, 0, .062f), shade, ivory, 3.41f, 5.87f, .57f);
        arch(threshold.moved(0, 0, .11f), dark, gold, 2.93f, 5.64f, .18f);
        arch(threshold.moved(0, 0, .14f), timber, shell, 2.52f, 5.18f, .32f);
        for (int i = -4; i <= 4; ++i) panel(threshold, dark, .506f * i, 2.49f, .186f, .047f, 4.98f, .04f);
        for (float y : {.52f, 3.88f, 4.98f}) panel(threshold, gold, 0, y, .22f, 4.91f, .113f, .078f);
        for (float side : {-1.f, 1.f}) {
            band(threshold.moved(side * .38f, 2.27f), sun, .124f, .204f, .245f, 12);
            for (int i = 0; i < 2; ++i) {
                const auto foot = threshold.at(side * (2.915f + .57f * i), 0, .32f);
                const float height = 5.42f + .42f * i;
                m.tower(ivory, foot, .224f, .197f, height, 8);
                m.tower(gold, foot + vec3(0, height - .26f, 0), .25f, .343f, .29f, 8);
            }
            m.beam(ivory, front.at(side * 3.86f, 8.33f, .42f), front.at(0, 13.83f, .42f), .45f, .47f);
            m.beam(gold, front.at(side * 3.86f, 8.54f, .68f), front.at(0, 14.04f, .68f), .11f, .16f);
            for (int step : {0, 4, 7}) {
                const float y = .17f * (8 - step);
                const auto base = front.at(side * (3.38f + .169f * step), y, .34f + .61f * step);
                m.tower(shell, base, .305f, .217f, .93f, 8);
                m.tower(gold, base + vec3(0, .93f, 0), .29f, .29f, .117f, 8);
            }
        }
        rose(threshold.moved(0, 6.51f, .21f), 1.255f);
        band(front.moved(0, 11.62f), sun, 0, .484f, .41f, 8);
    }

    void belfry() {
        const vec3 center{0, 0, 6.3f};
        m.box(shell, {0, 11.86f, 6.3f}, {8.8f, 23.72f, 8.8f});
        for (float y : {14.62f, 23.53f}) {
            m.box(ivory, center + vec3(0, y, 0), {9.56f, .56f, 9.56f});
            m.box(gold, center + vec3(0, y + .32f, 0), {9.72f, .144f, 9.72f});
        }
        clockFace({{0, 19.16f, 10.7f}}, 3.499f);
        for (float side : {-1.f, 1.f}) {
            clockFace({{4.4f * side, 19.16f, 6.3f}, {0, 0, -side}}, 3.19f);
            for (float z : {2.16f, 10.44f}) {
                const vec3 foot{side * 4.14f, 0, z};
                m.box(ivory, foot + vec3(0, 11.72f, 0), {.826f, 23.44f, .826f});
                turret(foot + vec3(0, 23.91f, 0), .683f, 2.52f, 4.26f, jade);
            }
            // 两翼钟塔高度不同，较近的一座压低以露出侧面表盘。
            const float height = side > 0 ? 14.76f : 17.87f;
            const vec3 wing{side * 6.86f, 0, 8.3f};
            m.box(shell, wing + vec3(0, height / 2, 0), {4.48f, height, 4.48f});
            const Wall face{wing + vec3(0, 0, 2.24f)};
            const Wall outer{wing + vec3(side * 2.24f, 0, 0), {0, 0, -side}};
            window(face.moved(0, 1.58f), 1.11f, 4.25f);
            for (const auto& wall : {face, outer}) {
                window(wall.moved(0, 8.97f), 1.17f, height - 11.57f);
                for (float sign : {-1.f, 1.f})
                    panel(wall, ivory, 1.97f * sign, height / 2, .023f, .33f, height, .31f);
            }
            for (float y : {8.375f, height - .18f}) {
                m.box(ivory, wing + vec3(0, y, 0), {4.92f, .42f, 4.92f});
                m.box(gold, wing + vec3(0, y + .206f, 0), {4.96f, .116f, 4.96f});
            }
            spire(wing + vec3(0, height + .082f, 0), 2.57f, side > 0 ? 10.41f : 13.42f, verdigris);
        }

        // 上层悬钟亭保留贯通视线。支柱包围钟体，中间露出铜钟和钟舌。
        const auto up = [&](float y) { return center + vec3(0, y, 0); };
        m.tower(shade, up(23.91f), 4.26f, 3.64f, .54f, 8);
        m.tower(gold, up(24.45f), 3.68f, 3.68f, .16f, 8);
        for (int i = 0; i < 8; ++i) {
            const float a = (i + .5f) * turn / 8;
            const vec3 offset = 3.12f * vec3(std::cos(a), 0, std::sin(a));
            m.tower(ivory, up(24.61f) + offset, .32f, .26f, 4.19f, 8);
            m.tower(gold, up(28.36f) + offset, .29f, .49f, .44f, 8);
        }
        m.tower(gold, up(25.43f), 1.754f, 1.247f, .55f, 16);
        m.tower(verdigris, up(25.98f), 1.247f, .82f, 1.92f, 16);
        m.tower(gold, up(27.9f), .82f, .27f, .66f, 16);
        m.tower(gold, up(28.56f), .27f, .27f, .38f, 8);
        m.tower(sun, up(24.88f), .09f, .35f, .31f, 8);
        m.tower(gold, up(25.19f), .35f, .16f, .39f, 8);
        m.tower(ivory, up(28.8f), 3.53f, 4.19f, .64f, 8);
        spire(up(29.44f), 4.56f, 15.29f, jade);
    }
};

} // 匿名命名空间结束

void buildIslandBasilica(IslandModel& m) {
    BellHall hall{m};
    hall.nave();
    hall.belfry();
    hall.entrance();
}

} // 命名空间 realtimerenderingengine
