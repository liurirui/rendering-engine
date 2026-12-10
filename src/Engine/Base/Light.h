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

struct DirectionalShadowSettings {
    int width = 800;
    int height = 600;
    float extent = 38.0f;
    float nearPlane = 12.0f;
    float farPlane = 75.0f;
};

class Light {
public:
    //initialization
    Light(LightType type, const glm::vec3& color, float intensity);

    virtual ~Light();

    LightType getType() const;    //get light type

    glm::vec3 getColor() const;   //get light color

    float getIntensity() const;   //get light intensity

    void setColor(const glm::vec3& color);
    
    void setIntensity(float intensity);

    void turnOn();

    void turnOff();

    bool Switch = true;         // light status

protected:
    LightType type;
    glm::vec3 color;
    glm::vec3 colorOn;           // The color when the light source is on 
    glm::vec3 colorOff;          // The color when the light source is off
    float intensity;
    float intensityOrigin;      // the intensity of the light when it is turned on
};


class DirectionLight : public Light {
public:
    DirectionLight(const glm::vec3& direction, const glm::vec3& color, float intensity);
    ~DirectionLight();

    void setDirection(const glm::vec3& direction);
    glm::vec3 getDirection() const;

    DirectionalShadowSettings shadowSettings;

private:
    glm::vec3 direction;  // Direction of directional light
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
    void setAttenuation(float constant, float linear, float quadratic);

private:
    glm::vec3 position;          // The position of the point light source
    float constant = 1.0f;       // Decay constant term
    float linear = 0.09f;        // decay linear term
    float quadratic = 0.032f;    // decay quadratic term
    float range = 8.0f;          // finite point-light influence range
};

using LightCollection = std::vector<std::unique_ptr<Light>>;

NAMESPACE_END
