#pragma once
#include "Constants.h"
#include <glm/glm.hpp>
#include <memory>
#include <vector>

NAMESPACE_START
enum class LightType {
    Direction,
    Point,
    Spot
};

enum class DirectionalShadowFilter { Hard, PCF3x3, PCF5x5 };
enum class LocalLightAttenuationModel { Legacy, InverseSquare };

struct DirectionalShadowSettings {
    int width = 800;
    int height = 600;
    // 固定投影兼容模式使用这三个字段，单位与世界坐标一致。
    float extent = 38.0f;
    float nearPlane = 12.0f;
    float farPlane = 75.0f;
    // 默认拟合相机的可见切片。maxDistance 是从相机沿前向量测量的最远拟合距离。
    bool fitCamera = true;
    float maxDistance = 40.0f;
    // 拟合模式支持 1、3、4 级。分割系数从均匀过渡到对数，混合比例按每段视距计算。
    unsigned int cascadeCount = 1;
    float splitLambda = .5f;
    float cascadeBlendFraction = .1f;
    bool visualizeCascades = false;
    DirectionalShadowFilter filter = DirectionalShadowFilter::PCF3x3;
    // 接收端比较偏置使用各级投影的世界纹素，斜面额外按坡度加权。
    float constantBiasTexels = .25f;
    float slopeBiasTexels = .75f;
};

class Light {
public:
    Light(LightType type, const glm::vec3& color, float intensity);

    virtual ~Light();

    LightType getType() const;

    glm::vec3 getColor() const;

    float getIntensity() const;

    void setColor(const glm::vec3& color);
    
    void setIntensity(float intensity);

    void turnOn();

    void turnOff();

    bool Switch = true;         // 光源开关

protected:
    LightType type;
    glm::vec3 color;
    glm::vec3 colorOn;           // 开启时的颜色
    glm::vec3 colorOff;          // 关闭时的颜色
    float intensity;
    float intensityOrigin;      // 开启时恢复的光照强度
};


class DirectionLight : public Light {
public:
    DirectionLight(const glm::vec3& direction, const glm::vec3& color, float intensity);
    ~DirectionLight();

    void setDirection(const glm::vec3& direction);
    glm::vec3 getDirection() const;
    // 表面和介质渲染共用的启用条件。开关可在保留原强度时临时停止发光。
    bool isActive() const;

    DirectionalShadowSettings shadowSettings;

private:
    glm::vec3 direction;  // 方向光的照射方向
};


class PointLight :public Light {
public:
    PointLight(const glm::vec3& position, const glm::vec3& color, float intensity);
    ~PointLight();

    glm::vec3& getPosition();
    const glm::vec3& getPosition() const { return position; }
    void setPosition(const glm::vec3& position);

    float getConstantAttenuation() const;
    float getLinearAttenuation() const;
    float getQuadraticAttenuation() const;
    float getRange() const;
    void setRange(float value);
    // 旧接口使用无量纲强度和常数、一次、二次项。调用时选择旧衰减模式。
    void setAttenuation(float constant, float linear, float quadratic);
    // 一世界单位按一米计算，聚光灯使用锥轴方向光强。平方反比模式需要有限作用距离。
    void setIntensityCandela(float candela);
    LocalLightAttenuationModel attenuationModel() const { return attenuationModel_; }

    // 点光启用时需要六个阴影瓦片。聚光灯默认启用，只需要一个瓦片。
    bool castShadows = false;

protected:
    PointLight(LightType type, const glm::vec3& position, const glm::vec3& color, float intensity);

private:
    glm::vec3 position;          // 点光源位置
    float constant = 1.0f;       // 距离衰减的常数项
    float linear = 0.09f;        // 距离衰减的一次项
    float quadratic = 0.032f;    // 距离衰减的二次项
    float range = 8.0f;          // 点光源的有效作用半径
    LocalLightAttenuationModel attenuationModel_ = LocalLightAttenuationModel::Legacy;
};

class SpotLight final : public PointLight {
public:
    SpotLight(const glm::vec3& position, const glm::vec3& direction, const glm::vec3& color, float intensity);

    // 方向从灯指向受光区域。锥角是相对于该方向的半角，单位为度。
    const glm::vec3& getDirection() const { return direction_; }
    void setDirection(const glm::vec3& direction);
    void setCone(float innerHalfAngle, float outerHalfAngle);
    float innerHalfAngle() const { return innerHalfAngle_; }
    float outerHalfAngle() const { return outerHalfAngle_; }

private:
    glm::vec3 direction_{0.f, -1.f, 0.f};
    float innerHalfAngle_ = 20.f;
    float outerHalfAngle_ = 30.f;
};

using LightCollection = std::vector<std::unique_ptr<Light>>;

NAMESPACE_END
