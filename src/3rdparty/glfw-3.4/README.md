# GLFW 3.4

本目录取自 [GLFW 3.4](https://github.com/glfw/glfw/tree/7b6aead9fb88b3623e3b3725ebb42670cbe4c579)，采用 [zlib/libpng 许可证](LICENSE.md)。随附文件中的第三方许可声明保留在各自文件内。

本仓收录上游的 `CMakeLists.txt`、`CMake/`、`include/`、`src/`、`deps/mingw/`、`deps/wayland/`、`LICENSE.md` 和 `CONTRIBUTORS.md`。仅整理行尾空白与文件末空行，省略示例、独立测试、文档及其依赖。

通过主仓顶层 CMake 构建 `glfw` 目标。默认静态链接到窗口宿主和图形测试，无需单独安装或分发 GLFW DLL。
