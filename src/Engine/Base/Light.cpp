#include"Light.h"
#include <algorithm>
#include <cmath>
NAMESPACE_START

Light::Light(LightType type, const glm::vec3& color, float intensity) {
    this->type = type;
    this->color = color;
    this->colorOn = color;
    this->colorOff = glm::clamp(color, glm::vec3(0.0f), glm::vec3(1.0f))* 0.1f;
    this->intensity = intensity;
    this->intensityOrigin = intensity;
}

Light::~Light() = default;

LightType Light::getType() const { 
    return type; 
}

glm::vec3 Light::getColor() const {
    return color;
}

float Light::getIntensity() const { 
    return intensity; 
}

void Light::setColor(const glm::vec3& color) { 
    this->color = color; 
}

void Light::setIntensity(float intensity) { 
    this->intensity = intensity; 
}

void Light::turnOn() {
    setColor(colorOn);
    setIntensity(intensityOrigin);
}

void Light::turnOff() {
    setColor(colorOff);
    setIntensity(0.0f);
}

DirectionLight::DirectionLight(const glm::vec3& direction, const glm::vec3& color, float intensity)
    : Light(LightType::Direction, color, intensity) {
    this->direction = direction;
}

DirectionLight::~DirectionLight() {}

glm::vec3 DirectionLight::getDirection() const { 
    return direction; 
}

bool DirectionLight::isActive() const {
    const float directionLength = glm::length(direction);
    return Switch && std::isfinite(directionLength) && directionLength >= 1e-6f &&
        std::isfinite(intensity) && intensity > 0.f && !glm::any(glm::isnan(color)) &&
        !glm::any(glm::isinf(color)) && glm::all(glm::greaterThanEqual(color, glm::vec3(0.f)));
}

void DirectionLight::setDirection(const glm::vec3& direction) { 
    this->direction = direction; 
}

PointLight::PointLight(const glm::vec3& position, const glm::vec3& color, float intensity)
    : PointLight(LightType::Point, position, color, intensity) {}

PointLight::PointLight(LightType type, const glm::vec3& position, const glm::vec3& color, float intensity)
    : Light(type, color, intensity), position(position) {}

PointLight::~PointLight() {}

glm::vec3& PointLight::getPosition() { 
    return this->position; 
}

void PointLight::setPosition(const glm::vec3& position) { 
    this->position = position; 
}

float PointLight::getConstantAttenuation() const { 
    return constant; 
}

float PointLight::getLinearAttenuation() const { 
    return linear; 
}

float PointLight::getQuadraticAttenuation() const { 
    return quadratic; 
}

float PointLight::getRange() const {
    return range;
}

void PointLight::setRange(float value) {
    range = value > 0.01f ? value : 0.01f;
}

void PointLight::setAttenuation(float constant, float linear, float quadratic) {
    this->constant = constant;
    this->linear = linear;
    this->quadratic = quadratic;
    attenuationModel_ = LocalLightAttenuationModel::Legacy;
}

void PointLight::setIntensityCandela(float candela) {
    attenuationModel_ = LocalLightAttenuationModel::InverseSquare;
    intensityOrigin = std::isfinite(candela) ? (std::max)(0.f, candela) : 0.f;
    setIntensity(intensityOrigin);
}

SpotLight::SpotLight(const glm::vec3& position, const glm::vec3& direction, const glm::vec3& color, float intensity)
    : PointLight(LightType::Spot, position, color, intensity) {
    castShadows = true;
    setDirection(direction);
}

void SpotLight::setDirection(const glm::vec3& direction) {
    const auto length = glm::length(direction);
    if (std::isfinite(length) && length > 1e-6f) direction_ = direction / length;
}

void SpotLight::setCone(float innerHalfAngle, float outerHalfAngle) {
    if (!std::isfinite(innerHalfAngle) || !std::isfinite(outerHalfAngle)) return;
    outerHalfAngle_ = std::clamp(outerHalfAngle, .5f, 85.f);
    innerHalfAngle_ = std::clamp(innerHalfAngle, 0.f, outerHalfAngle_);
}

NAMESPACE_END
