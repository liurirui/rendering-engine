#pragma once

#include <string>
#include <string_view>

namespace realtimerenderingengine {

class Mesh;
class SceneNode;

// 在当前 ImGui 帧内按实际字体选用中文或原文。uiText 未命中时借用传入的零结尾字符串。
bool chineseUi();
const char* uiText(const char* original);
std::string uiMessage(std::string_view message);

// 预设场景可使用中文显示名。返回值借用原对象或静态词表，禁止用于标识对象或写入项目。
const char* meshCaption(const Mesh& mesh);
const char* nodeCaption(const SceneNode& node);

}
