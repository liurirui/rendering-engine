#pragma once
#include <Renderer/Billboard.h>
#include <array>


NAMESPACE_START
struct RenderFrameOptions;
struct SurfaceWeather;

// 类型跟随项目实例。相同天气取可见节点的并集，不按副本数量叠加密度。
enum class WeatherKind { None, Rain, Snow, Hail, Fog, Wind, Leaves, Gusts, Overcast, SnowMist, WetGround, SnowCover };
inline bool isWeather(WeatherKind kind) {
    return kind >= WeatherKind::Rain && kind <= WeatherKind::SnowCover;
}
inline bool isSurfaceWeather(WeatherKind kind) {
    return kind == WeatherKind::WetGround || kind == WeatherKind::SnowCover;
}

inline bool hasWeatherParticles(WeatherKind kind) {
    return kind == WeatherKind::Rain || kind == WeatherKind::Snow || kind == WeatherKind::Hail ||
        kind == WeatherKind::Leaves || kind == WeatherKind::Gusts;
}

struct WeatherControls {
    static constexpr unsigned maxStrength = 2;
    float strength = 1.f; // 降水和飘叶控制数量，风场控制风速，雾控制消光。
    float speed = 1.f;
    float size = 1.f;

    // 地表层可单独预览。自动时 strength 是覆盖上限，手动时是直接指定的覆盖量。
    bool automatic = true;
    float accumulationSeconds = 8.f;
    float clearingSeconds = 24.f;
    float puddles = .85f;
    float rippleStrength = .8f;
    float slopeDegrees = 56.f;
    bool reflectPuddles = false;

    bool valid() const {
        return strength >= 0.f && strength <= maxStrength && speed >= .1f && speed <= 3.f && size >= .25f && size <= 3.f &&
            accumulationSeconds >= .25f && accumulationSeconds <= 300.f &&
            clearingSeconds >= .25f && clearingSeconds <= 600.f && puddles >= 0.f && puddles <= 1.f &&
            rippleStrength >= 0.f && rippleStrength <= 2.f && slopeDegrees >= 5.f && slopeDegrees <= 85.f;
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
    void applyToFrame(RenderFrameOptions& frame, const SurfaceWeather& surface) const;
    // 由宿主按实际时间推进一次。固定回放从零时刻直接求值，不依赖渲染次数。
    void advanceSurface(SurfaceWeather& surface, double elapsed) const;
    void append(double seconds, const glm::vec3& eye, const std::shared_ptr<Texture2D>& atlas, Billboards& out) const;
private:
    std::array<WeatherControls, unsigned(WeatherKind::SnowCover) + 1> layers_{};
};
NAMESPACE_END
