#pragma once

#include <Base/Logger.h>
#include <RHI/RenderContext.h>
#include <exception>

NAMESPACE_START

template<typename Command>
bool runRenderCommand(const char* operation, Command&& command) {
    try {
        command();
        return true;
    } catch (const std::exception& error) {
        Logger::Error(std::string(operation) + ": " + error.what());
    } catch (...) {
        Logger::Error(std::string(operation) + ": unknown exception");
    }
    return false;
}

// 只在 beginRendering 成功后调用。绘制与结束分别捕获异常，失败也要归还宿主状态并检查后端错误。
// 需要在结束前归还临时绑定的阶段应在 record 内用作用域对象管理它们。
template<typename Command>
bool recordAndEndRendering(RenderContext& context, const char* operation, Command&& record) {
    const bool recorded = runRenderCommand(operation, record);
    const bool ended = runRenderCommand(operation, [&] { context.endRendering(); });
    return context.checkErrors(operation) && recorded && ended;
}

NAMESPACE_END
