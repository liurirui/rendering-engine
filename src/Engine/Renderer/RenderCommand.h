#pragma once

#include <Base/Logger.h>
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

NAMESPACE_END
