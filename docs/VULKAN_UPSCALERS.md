# Vulkan 外部时域放大器

## FSR 3.1.4

Windows x64 适配器使用 AMD FidelityFX SDK 1.1.4（Git tag `v1.1.4`，MIT）。从官方源码构建 Vulkan DLL，并修正该版本亮度历史的图像格式声明。官方签名预构建 DLL 的着色器仍使用不匹配的声明。应用从可执行文件所在目录加载修正版，部署名为 `render_engine_fidelityfx_vk.dll`。引擎仓库不附带 SDK 文件；分发 DLL 时需附 SDK 的版权和许可。 [SDK 发布包](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v1.1.4) · [许可](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.4/LICENSE.txt) · [AMD 上游问题](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/issues/161)

在 SDK 文件 `sdk/include/FidelityFX/gpu/fsr3upscaler/ffx_fsr3upscaler_callbacks_glsl.h` 中，把 `FSR3UPSCALER_BIND_UAV_LUMA_HISTORY` 声明的图像格式改为 `rgba16f`。其对应的两张图像本身使用 RGBA16F。设置 `VULKAN_SDK`，从引擎仓库根目录运行以下 PowerShell 命令。示例使用本机的 Visual Studio 2019 x64 生成器。

```powershell
$fidelityFxSdk = (Resolve-Path '<FidelityFX-SDK-1.1.4>').Path
cmake -S "$fidelityFxSdk/ffx-api" -B build/ffx-api-vk -G 'Visual Studio 16 2019' -A x64 -DFFX_API_BACKEND=VK_X64
cmake --build build/ffx-api-vk --config Release --target amd_fidelityfx_vk
cmake -S . -B build/vulkan-fsr -G 'Visual Studio 16 2019' -A x64 -DBUILD_VULKAN=ON "-DRENDER_ENGINE_FSR_SDK_ROOT=$fidelityFxSdk"
cmake --build build/vulkan-fsr --config Release
Copy-Item "$fidelityFxSdk/ffx-api/bin/amd_fidelityfx_vk.dll" build/vulkan-fsr/src/Example/Release/render_engine_fidelityfx_vk.dll
Copy-Item "$fidelityFxSdk/ffx-api/bin/amd_fidelityfx_vk.dll" build/vulkan-fsr/tests/Release/render_engine_fidelityfx_vk.dll
ctest --test-dir build/vulkan-fsr -C Release -R 'fsr_vulkan|external_upscaler_fallback' --output-on-failure
.\build\vulkan-fsr\src\Example\Release\example.exe --backend=vulkan --vk-validation --upscaler=fsr --render-scale=0.67 --taa-demo
```

Vulkan 设备须提供共用的图形与计算队列、Compute 子组运算、独立深度和模板布局及 SDK 所用的可写图像格式。支持 FP16 时，逻辑设备还须启用 SDK 着色器使用的整数 16 位能力。设备能力不足、DLL 缺失或不包含 3.1.4 provider 时使用原生 TAA。`fsr_vulkan` 标记跳过意味着当次环境未运行 FSR。通过时日志报告 provider 版本、实际方式和线性 HDR 采样值。

从仓库根目录运行 `.\build\vulkan-fsr\tests\Release\backend_render_parity.exe --verify-fsr build/fsr-capture` 可逐帧导出显示结果和场景速度图。各帧覆盖原生网格、0.67 与 0.5 比例、平移和显式历史重置。速度图以红绿表示带符号的场景网格位移，以蓝色表示速度大小，分别按 8 px/帧的范围编码。

当前接入超分。FSR 使用单采样场景颜色、设备深度、稳定运动和相机抖动。场景网格的透明区域响应遮罩跟随光栅抖动，色调映射与界面在放大之后。相同场景和显示尺寸使用原生 TAA。

## XeSS-SR 2.0.2

使用 Intel XeSS SDK `v3.0.2` 所带的 XeSS-SR 2.0.2 Windows x64 DLL。引擎通过 DLL 查询 Vulkan 最低版本、实例及设备扩展和设备特性。必需项包括可写图像无格式写入及可变描述符类型。运行库还会根据设备请求可用的整数 8 位和整数点积特性。分发 `libxess.dll` 时保留 Intel Simplified Software License 和原有版权声明。 [SDK v3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2) · [许可](https://github.com/intel/xess/blob/v3.0.2/LICENSE.txt) · [Vulkan 开发指南](https://github.com/intel/xess/blob/v3.0.2/doc/xess_sr_developer_guide_english.md)

```powershell
$xessSdk = (Resolve-Path '<XeSS-SDK-3.0.2>').Path
cmake -S . -B build/vulkan-xess -G 'Visual Studio 16 2019' -A x64 -DBUILD_VULKAN=ON "-DRENDER_ENGINE_XESS_SDK_ROOT=$xessSdk"
cmake --build build/vulkan-xess --config Release
Copy-Item "$xessSdk/bin/libxess.dll" build/vulkan-xess/src/Example/Release/
Copy-Item "$xessSdk/bin/libxess.dll" build/vulkan-xess/tests/Release/
ctest --test-dir build/vulkan-xess -C Release -R 'xess_vulkan|external_upscaler_fallback' --output-on-failure
.\build\vulkan-xess\src\Example\Release\example.exe --backend=vulkan --vk-validation --upscaler=xess --render-scale=0.67 --taa-demo
```

XeSS-SR 根据当前显示尺寸和实际场景尺寸选择 SDK 可接受的最高质量档。动态分辨率先复用当前档位允许的尺寸区间，越界时重新匹配。没有匹配档位的帧沿用原生 TAA。XeSS 的输出采用与输入一致的线性 HDR 格式，响应遮罩使用稳定场景网格。可用性报告会区分运行库缺失、设备不支持和 Vulkan 要求无法满足。诊断入口 `backend_render_parity.exe --verify-xess build/xess-capture` 使用同样的场景和导出方式。

## DLSS Super Resolution 310.9.16

Windows x64 适配器使用 NVIDIA DLSS SDK `v310.9.16` 的 Vulkan NGX 入口。按 SDK 探测 NVIDIA RTX 设备、驱动能力、Super Resolution 和所需 Vulkan 扩展，并为缓冲设备地址启用 Vulkan 1.2 特性。安装 SDK 头文件和匹配 C 运行库的 NGX 链接库。随应用部署的 `nvngx_dlss.dll` 须符合 NVIDIA RTX SDKs LICENSE 的分发条款。 [DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16) · [许可](https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt) · [编程指南](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS_Programming_Guide_Release.pdf)

```powershell
$dlssSdk = (Resolve-Path '<DLSS-SDK-310.9.16>').Path
cmake -S . -B build/vulkan-dlss -G 'Visual Studio 16 2019' -A x64 -DBUILD_VULKAN=ON "-DRENDER_ENGINE_DLSS_SDK_ROOT=$dlssSdk"
cmake --build build/vulkan-dlss --config Release
Copy-Item "$dlssSdk/lib/Windows_x86_64/rel/nvngx_dlss.dll" build/vulkan-dlss/src/Example/Release/
Copy-Item "$dlssSdk/lib/Windows_x86_64/rel/nvngx_dlss.dll" build/vulkan-dlss/tests/Release/
ctest --test-dir build/vulkan-dlss -C Release -R 'dlss_vulkan|external_upscaler_fallback' --output-on-failure
.\build\vulkan-dlss\src\Example\Release\example.exe --backend=vulkan --vk-validation --upscaler=dlss --render-scale=0.67 --taa-demo
```

NGX 使用应用目录的 DLL，并将运行数据写入当前目录下的 `logs/ngx`。每个显示尺寸及质量档使用 SDK 报告的标称输入尺寸创建特性，每帧再提交允许范围内的实际场景子矩形。运行库、驱动功能或尺寸要求无法满足时，同帧使用原生 TAA。诊断入口 `backend_render_parity.exe --verify-dlss build/dlss-capture` 导出同样的对照图；测试跳过代表本次没有运行 DLSS。

FSR 和 XeSS 的对照同时导出 `*-response.ppm`。遮罩以可见透明物体屏幕包围区域为依据，因此会覆盖此范围内的其他表面。DLSS 随当前模型使用基础输入，编程指南的「Biasing the Current Frame」节对最新模型的遮罩用途有限制。 [DLSS 编程指南](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS_Programming_Guide_Release.pdf)
