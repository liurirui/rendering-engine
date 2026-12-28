#pragma once
#include <Renderer/Billboard.h>
#include <array>


NAMESPACE_START
struct RenderFrameOptions;

// 类型跟随项目实例。相同天气取可见节点的并集，不按副本数量叠加密度。
enum class WeatherKind { None, Rain, Snow, Hail, Fog, Wind, Leaves, Gusts, Overcast, SnowMist };
inline bool isWeather(WeatherKind kind) {
    return kind >= WeatherKind::Rain && kind <= WeatherKind::SnowMist;
}

inline bool hasWeatherParticles(WeatherKind kind) {
    return kind == WeatherKind::Rain || kind == WeatherKind::Snow || kind == WeatherKind::Hail ||
        kind == WeatherKind::Leaves || kind == WeatherKind::Gusts;
}

struct WeatherControls {
    float strength = 1.f; // 降水和飘叶控制数量，风场控制风速，雾控制消光。
    float speed = 1.f;
    float size = 1.f;

    bool valid() const {
        return strength >= 0.f && strength <= 2.f && speed >= .1f && speed <= 3.f && size >= .25f && size <= 3.f;
    }
};

class Weather {
public:
    void enable(WeatherKind kind, const WeatherControls& controls) {
        if (isWeather(kind) && controls.valid() && controls.strength > strength(kind))
            layers_[unsigned(kind)] = controls;
    }
    float strength(WeatherKind kind) const { return isWeather(kind) ? layers_[unsigned(kind)].strength : 0.f; }
    Weather() { for (auto& layer : layers_) layer.strength = 0.f; }
    bool has(WeatherKind kind) const { return strength(kind) > 0.f; }
    bool hasAtmosphere() const;
    std::size_t particleBudget() const;
    // 只写当帧参数。项目的常驻雾、分区设置和颜色校正不随天气开关改写。
    void applyAtmosphere(RenderFrameOptions& frame) const;
    void append(double seconds, const glm::vec3& eye, const std::shared_ptr<Texture2D>& atlas, Billboards& out) const;
private:
    std::array<WeatherControls, unsigned(WeatherKind::SnowMist) + 1> layers_{};
};
NAMESPACE_END
