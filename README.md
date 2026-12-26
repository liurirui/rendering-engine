# Render Engine

一个基于 C++17、GLFW 和 Assimp 实现的中小型实时渲染引擎。OpenGL 与可选的 Vulkan 1.3 后端共用模型导入、metallic-roughness PBR、IBL、阴影、HDR/Bloom 和后处理。模型查看器是独立的应用目标。

## 构建

需要支持 C++17 的编译器。项目声明的 CMake 配置下限是 3.8，本文的构建和测试命令需要 CMake 3.20 或更高版本。使用 Visual Studio 2022 生成工程时需要 CMake 3.21 或更高版本。

在 Windows 上克隆主仓后，双击 `build_project.bat` 即可生成 Visual Studio 工程。首次运行需要 Git 和网络以获取 `resources`。资源版本匹配时只做本地检查。已有构建目录同时关闭 Viewer 和测试时会跳过资源准备。

更新主仓后，脚本会将干净且未切换到分支的资源子模块同步到主仓指定版本。若版本不同且资源仓正处于本地分支或有未提交改动，脚本会保留现场并提示。请先保存自己的工作，再决定是否执行以下命令。

```powershell
git submodule update --init -- resources
```

Viewer 和图形测试直接编译主仓的 [GLFW 3.4 源码](src/3rdparty/glfw-3.4)，默认静态链接，无需下载 GLFW 或部署 DLL。同时关闭 `BUILD_VIEWER` 和 `BUILD_TESTING` 时不编译 GLFW。旧版已初始化的 `src/3rdparty/glfw` 可以在更新主仓前执行 `git submodule deinit -- src/3rdparty/glfw` 注销。新版使用独立目录，保留旧目录也不影响构建。

也可直接使用 CMake 离线配置和构建。此路径不执行 Git 操作，运行 Viewer 或图形测试前需自行准备上面的资源。

```powershell
cmake -S . -B build
cmake --build build --config Release
```

脚本在新目录使用 CMake 检测到的默认 Visual Studio 生成器和 x64 架构，有 CMake 缓存时沿用其中的生成器。可以指定其他 Visual Studio 生成器和独立目录，例如 `.\build_project.bat "Visual Studio 16 2019" "build/vs2019"`。切换生成器时使用新目录。

使用 Visual Studio 生成器时，首次打开 `build/RenderEngine.sln`（VS 2026 可能生成 `build/RenderEngine.slnx`），默认启动项是 `Viewer` 文件夹中的 `example`。如果 Visual Studio 已保存过启动项，可右键 `example` 选择“设为启动项目”。引擎、第三方库、回归测试和构建工具分别位于各自的解决方案文件夹。只需构建 Viewer 时，可加 `-DBUILD_TESTING=OFF` 关闭测试目标。

默认启用回归测试，可运行 `ctest --test-dir build -C Release --output-on-failure`。构建 `example` 时，所需的运行时 DLL 会自动复制到可执行文件所在目录。

运行程序：

```powershell
.\build\src\Example\Release\example.exe
```

运行日志位于 `logs/engine.log`。Shader 编译、模型/贴图加载、Framebuffer 完整性和 OpenGL debug callback 信息会同时输出到日志控制台。

### Vulkan 后端

使用 Vulkan 1.3 驱动和带 shaderc、SPIRV-Cross 的 LunarG Vulkan SDK，并使用 CMake 3.23 或更高版本校验 SDK 版本。设置 `VULKAN_SDK` 指向 SDK 后，在独立构建目录启用 Vulkan。

```powershell
cmake -S . -B build/vulkan -DBUILD_VULKAN=ON
cmake --build build/vulkan --config Release
.\build\vulkan\src\Example\Release\example.exe --backend=vulkan
```

每次启动固定选择一个后端。默认是 OpenGL，使用 `--vk-validation` 可开启 Vulkan 验证层。Vulkan Viewer 呈现共享渲染流程的输出，ImGui 编辑面板由 OpenGL Viewer 提供。

给任一 Viewer 加 `--shadow-demo` 可查看远离原点的方向光阴影。画面中央的方形阴影来自相机左侧视野外的投影体。启用 Vulkan 的构建可用 CTest `directional_shadow_parity` 对照两个后端及原点附近的同一场景。

与 `--shadow-demo` 一起使用 `--shadow-cascades=3` 或 `--shadow-cascades=4` 可启用级联，再加 `--shadow-cascade-debug` 显示级联颜色和交界混合。启用 Vulkan 的构建可用 CTest `directional_cascade_parity` 对照两端的遮挡、颜色和最远切档距离。

`--shadow-filter=hard|3x3|5x5` 可在阴影演示选择单点、3×3 或 5×5 PCF，默认 3×3。从仓库根目录运行 `backend_render_parity.exe --capture-directional-shadows build/shadow-evidence` 可导出同一场景在两端的滤波对照、相机移动帧和世界空间阴影边缘测量。目标目录须为空，PPM 存储线性 HDR 颜色限幅后的预览。

用 `--spot-shadow-demo` 打开远离原点的聚光灯阴影演示。画面显示聚光锥、软边和屏外投影体的遮挡。宿主可通过 `RenderFrameOptions::localShadows` 调节图集瓦片分辨率和预算，实际写出数量由 `RenderedFrame::localShadows` 报告。

用 `--point-shadow-demo` 查看点光的屏外遮挡。普通点光默认只照明，设置 `PointLight::castShadows` 后可在图集中占用六个瓦片。预算不足六个可用瓦片时该点光继续照明。

连续渲染时，`RenderedFrame::localShadows` 的 `renderedTiles` 与 `reusedTiles` 分别报告当前前向阶段可用的重绘和复用瓦片，`budgetRejectedTiles` 报告预算拒绝的请求。

点光和聚光默认保留旧衰减。宿主调用 `setIntensityCandela()` 可使用坎德拉和平方反比衰减，场景一单位按一米计算。光照在 `setRange()` 指定的半径内平滑淡出。`RenderedFrame::localLights` 分别报告固定前向数组截去的点光与聚光数量。

局部光在自动模式下预计超出固定的 8 点光和 8 聚光容量时，Vulkan 与 OpenGL 4.3 及以上会为内建 PBR 材质尝试 Forward+。用 `--clustered-lights` 可为少灯演示请求分簇，例如与 `--point-shadow-demo` 组合。OpenGL 4.2 和自定义材质使用固定数组。OpenGL 工作台的 Local Lighting 提供模式、容量和统计读回；宿主可在提交后调用 `Renderer::readLastClusterLightMetrics()` 读取索引请求数、实际写入数、溢出和单簇峰值。该调用可能等待 GPU 完成。

用 `--pbr-grid-demo` 打开材质球网格。上排为非金属，下排为金属，粗糙度从左到右为 0.08、0.26、0.44、0.66、0.91。启用 Vulkan 的构建可运行 CTest `pbr_grid_parity`，用固定 HDR 热点测量两端的线性 HDR 峰值及法线偏转。将 Vulkan Release 构建到 `build/vulkan` 后，可从仓库根目录在 PowerShell 中运行 `./build/vulkan/tests/Release/backend_render_parity.exe --capture-pbr-grid build/pbr-grid-evidence` 导出两端的基准与法线偏转预览，输出目录须为空。

在左侧层级点 **添加灯光或局部雾**，或选择已有灯和雾。灯图标和灯体都能选中光源，展开灯体的网格槽可单独修改外观。检查器可复制、移除、调整位置、方向、光强、范围、衰减、锥半角和阴影，雾可改形状、消光、反照率、柔边和噪声流速。拖动时按 Esc 可取消，松开后用工具栏撤销或重做。独立灯雾可随项目重开，移除灯体上的光源会保留外观。演示模式隐藏编辑辅助线。

经典场景与阴影示例中的灯可在层级里找到。隐藏父节点会同时停用下级灯。点光灯体材质的自发光与灯的照明强度彼此独立。

OpenGL 工作台顶栏可直接进入「星仪展厅」，也可从仓库根目录运行 `build/src/Example/Release/example.exe --scene=orrery`。切换「近景」观察铜环与星核，点「主体材质」调整粗糙度，按 Ctrl+Z 撤销。「主机位」返回全景。纯画面可加 `--no-ui`。操作见[工作台指南](docs/WORKBENCH_GUIDE.md)。

风汐岛的两个项目共用城区模型和 14 个机位。在场景菜单选择「风汐岛 · 湖心城」（`--scene=windtide`）或「风汐岛 · 写实 PBR」（`--scene=windtide-pbr`）。两版的材质、光照与显示设置分别保存。

用第 5 个机位俯瞰全城，第 6 个机位看神像全身和圣堂双塔。第 7 至 9 个机位依次查看酒馆、骑士院和圣堂后花园，第 10 个机位查看中庭和右侧回旋梯，第 11 个机位从侧前方近看神像的托掌和展翼，宽屏下可同时看到身后的双塔。第 12 个机位从圣堂方向看回廊和下城，第 13 个机位近看神像池的波纹与池底，第 14 个机位斜俯瞰全岛。旧存档若提示网格来源不匹配，请从场景菜单新建当前模板。

在场景菜单选择「汽车展厅 · PBR」，或运行 `build/src/Example/Release/example.exe --scene=showroom`。机位 1 至 4 分别展示闭门跑车、全景、轿车与 SUV，机位 5 展示前轮。机位 6 至 8 依次对准三辆车的前灯，机位 9 查看跑车尾部。三辆车均为静态外观高模。请使用当前版本配套的场景模板。

展开车辆并选择「金属车漆」，在材质检查器中保持底层粗糙度不变，切换清漆强度 0 和 1，再调清漆粗糙度，观察软箱倒影的宽度。选择「大灯发光芯」可调线性自发光颜色。展厅默认开启自发光遮罩泛光，在「渲染 → 后处理」中关闭 Bloom 可以单独观察灯具发光面。OpenGL 在没有其他抗锯齿或缩放请求时默认使用 2× SSAA。对比性能时可切到 1× 并单独开关屏幕空间反射。

未指定演示或模型时，Viewer 直接打开材质展台并选中首颗材质球。两个后端接受同一组展示 ID，`--scene=pbr` 是材质展台，`--scene=local-fog` 是光雾，`--scene=motion` 是运动测试，`--scene=character` 是可播放的 Vampire。已有演示参数仍可使用。`--tick=30` 将场景时间固定为 0.5 秒。`--scene-snapshot=build/character.ppm` 将已呈现的首帧写入现有目录后退出，可加 `--no-ui` 获取纯画面。Vulkan 窗口截图需要交换链传输读回能力。

工作台默认以 1280×720 启动。中间的场景画面用于左键选取、滚轮变焦和按住右键漫游。工具栏提供选择、移动、旋转与缩放。窄窗下用 **Panels** 临时打开面板。调整窗口大小后，等新画面显示再操作。体积切片、时域诊断和改变画面坐标的镜头效果下暂停视口交互。`--no-ui` 沿用全窗呈现。

Windows 工作台根据当前窗口 DPI 更新面板、控件和字体。字体超过 200% 后以 28 像素字形放大显示。窗口宽度不超过 1050 或高度不足 440 个逻辑像素时，用 **Panels** 或 **Layout** 临时查看面板，Esc 关闭。恢复尺寸后保留原停靠偏好。窗口很窄时，在 **Mode** 和 **Tools** 中找模式和工具，点击状态栏的 **Scene** 查看输出尺寸。用 `--workspace-dpi-replay` 配合 `--project=路径.renderproj --project-ui-replay=输出目录` 和窗口回放测试项目，可在真实窗口中注入 100% 与 150% 缩放，连续检查同一三角形的拾取并保存完整窗口。回放需支持 3840×2160 的窗口和读回。

工作台使用系统已安装的微软雅黑、黑体或宋体显示中文页签。没有匹配字体时改用内置西文字体，中文资源名可能缺字。检查器的 RGB 数值按线性空间输入，支持 HDR。点击旁边的色块按 sRGB 选色。色块和资产页基色预览都将线性值限制在 0 到 1 后编码显示，预览不会改写原值。资产页的数量表示当前场景中引用同一几何的网格槽数。状态栏 FPS 来自窗口呈现间隔，首次采样和暂停恢复期间显示 **Sampling FPS**。点击 **Profiler** 查看已有渲染统计。

顶栏的 **Edit**、**Debug**、**Present** 各自记住布局。用 **Layout** 折叠或恢复停靠区、显示指定面板、重置当前模式。按 M 临时最大化或还原，Esc 逐次关闭临时侧栏、退出最大化、从演示返回进入前的模式。演示不显示选框和变换工具，保留相机控制、机位复位和可关闭的状态栏。正常关闭时将三个布局一起写到 `%LOCALAPPDATA%\RenderEngine\workspace.layout`，可用 `--workspace-dir=目录` 指定独立配置目录。布局不写入项目。文件损坏时回退到默认布局，日志和布局菜单会提示。

拖动区域边缘调整宽高，双击分隔条恢复自适应尺寸。将页签拖到另一组的标签栏或同组其他页签的前后即可停靠或重排，空区域会在拖动时显示落点。右键页签或点击组末尾的 **...** 可以隐藏、移动或收起整组。空间不足时从 **...** 切换其他页签。

项目保存、打开和当前状态在 **File**。左栏可按名称搜索层级，勾选框只切换节点显隐。右栏在 **Inspector**、**Environment**、**Rendering** 之间切换，材质常用参数直接显示，其余按自发光、表面与贴图、清漆等用途分组。底栏可选取场景网格、查看引用数、导入模型、查看引擎日志、渲染统计及帧图汇总。

两个后端都可用 `--project=路径.renderproj` 启动并按文件预设恢复项目。带空格的参数用引号包住。切换后端时先保存并关闭当前窗口，再用同一项目路径和另一个 `--backend` 启动。工作台的 **Scene** 可切换展示场景，并记住本次运行中每个场景最近保存或打开的项目。打开、切换或关窗遇到未保存编辑时，可选择保存、放弃或取消。项目读取失败时原场景继续可用。预览和上传结束后可保存普通节点的变换和显隐。

窗口与离屏对照使用相同场景 ID，固定 `--tick=30`、800×600、曝光 1.35，并从新会话的首个抖动采样开始。使用 `--no-ui --scene-snapshot=现有目录/窗口.ppm` 取得窗口帧。启用 Vulkan 的构建可运行 CTest `viewer_scene_offscreen`，或用 `backend_render_parity --capture-viewer-gallery 输出目录 30` 导出同一机位的双端离屏帧。

| 场景 ID | 初始机位和资源 |
| --- | --- |
| `pbr` | 正对材质球网格，机位 (0, 0, 6.3)，使用程序化球体和 `newport_loft.hdr`。 |
| `local-fog` | 沿用材质展台机位和环境，叠加程序化盒体、球体介质。 |
| `light-shaft` | 聚光束。单个聚光灯照射流动的盒状雾，悬空的遮挡球同时在雾和舞台地面投影。 |
| `motion` | 正对测试图案，机位 (0, 0, 3)，使用程序化棋盘、静态细线和运动面板。 |
| `character` | 按角色 .50 秒姿态的可见包围球构图，使用 `dancing_vampire.dae` 及关联贴图、`wood.png` 和 `newport_loft.hdr`。 |

用 `--ssao` 或 `--gtao` 为实际单采样的内置 PBR 场景启用屏幕空间环境遮蔽。OpenGL 工作台的 Screen Space AO 面板可开关效果、选择算法、调节世界半径与强度，并查看实际模式及半分辨率。GTAO 程序不可用时使用 SSAO。多采样帧或缺少可用表面输入时，场景使用原有环境光照。使用 `screen_space_ao_gl`、`screen_space_gtao_gl` 或启用 Vulkan 后对应的 `_vulkan` 测试对照平墙、墙角、细杆与环境漫反射合成。

用 `--hi-z` 请求不透明视深层级。Vulkan Viewer 的 smoke 日志记录实际层数。`depth_hierarchy_gl`、`depth_hierarchy_gl42` 和 `depth_hierarchy_vulkan` 分别检验视深范围或能力回退。

用 `--ssr` 为单采样内置 PBR 场景开启屏幕空间反射。未命中时保留环境探针。可另加 `--ssr-trace` 导出命中辐亮度和置信度。OpenGL 工作台在 **Screen Space Reflections** 中可调节射线长度、命中容差和粗糙度上限。点击 **Measure SSR Hits** 读回下一帧的追踪命中率、命中数和未命中数。可用 `--pbr-grid-demo --ssr --ssr-metrics` 请求首帧测量，OpenGL 工作台显示样本，Vulkan Viewer 写入 `logs/engine.log`。命中率以有深度、朝向相机且低于粗糙度上限的不透明纹素为分母。实际合成已启用时，未命中项报告为探针回退。没有候选时单独提示，多采样或不具备 SSR 能力时报告不可用。`screen_space_reflection_gl`、`screen_space_reflection_gl42` 和 `screen_space_reflection_vulkan` 检验命中、探针替换及能力回退。

单击层级节点或视口对象可选择，Ctrl 单击切换成员，Shift 按场景树可见节点的深度优先顺序选取连续范围（不受折叠影响），Ctrl+Shift 追加范围。最后加入的对象为主选。选择工具下拖框取可见节点的投影中心，包含遮挡物后面的节点，Shift 加选，Ctrl 切换。按 Esc 取消框选。可在检查器名称旁锁定目标，切换选择后仍能编辑原对象，删除目标或切换场景自动解锁。按 F 或点聚焦，按当前朝向查看选择的可见范围，成功后会收起临时面板。

在底部 **资产** 面板，单击卡片可选择网格槽。先在检查器选中或锁定一个网格槽，再把另一张卡片的色块拖到检查器顶部框出的替换区，即可引用其基础材质。色块预览包含来源实例的覆盖，替换操作保留目标自己的覆盖。将导入模型卡片的名称拖到视口可新建整个模型实例，按 F 聚焦。新实例使用源文件的变换和材质，可能重叠，不复制展台的材质覆盖。Esc 或失焦取消，错类型会在状态栏提示。每次有效拖放都可一次撤销。

多选后，在未锁定的检查器拖动基础色可批量修改实例颜色。每个目标须有明确的可见网格槽。颜色不同时显示主选值，拖回主选起始值会恢复整组原色。单选时也可拖动基础色、粗糙度等参数，选择共享资产会影响使用该字段的所有实例。按 Esc、切出窗口或打开其他弹窗可取消预览，松开后一次撤销。要让某个实例显式保留当前继承值，请点该字段的覆盖按钮。

多选后用视口中的彩色轴变换整组，最后加入的节点是旋转和缩放轴心。点工具栏的世界轴或局部轴切换坐标系。吸附步长为移动 0.25 米、旋转 15 度、缩放 0.1 倍。拖动缩放中心可等比缩放，沿轴拖动只改变该方向。父子同选时只移动一次。若父变换不可逆，或变换要求节点表示剪切，整组操作会被拒绝。普通模型变换和显隐可以撤销、保存和重新打开。

在场景区用 Q、W、E、R 切换选择、移动、旋转和缩放。按住鼠标右键观察时，WASD 控制飞行，Q、E 上下移动。输入文字时快捷键让给文本框。Ctrl+Z 撤销，Ctrl+Y 或 Ctrl+Shift+Z 重做。灯雾参数可拖出面板再松开，按 Esc、切走窗口或打开弹窗会取消这次拖动。Esc 每次只退出一层。

在工作台点 **场景 → 聚光束**。点灯图标或层级里的 **聚光灯**，拖动位置、光照强度或外锥半角。取消勾选 **发光** 后光束和地面光斑应一起消失。按住拖动时按 Esc 取消，松开后可一次撤销。选 **盒状雾** 并降低消光，光束会变淡。用 **文件** 保存并重新打开项目，可恢复灯和雾。移动 **光束遮挡球** 可检查雾中暗区和地面投影，保存后重新打开，遮挡球保持编辑后的位置。演示模式隐藏辅助线。

聚光束预设从 4 像素瓦片起步，使用 64 层、每层 6 个局部光采样点，默认关闭体积历史。为适应大视口，在 4–8 像素内自动选取能容纳介质与积分图像的最小瓦片。窗口缩小后恢复细网格，面板显示实际边长。手动输入瓦片尺寸后固定使用指定值。场景雾设置中可把每层局部光采样数调为 1–8。每个采样点单独受灯数与阴影灯数上限约束。采样增多会增加注入开销，纹理预算只受网格和历史影响。8 像素仍然超出预算时沿用雾回退，局部光束可能不可见，可手动调大瓦片。局部雾和普通场景仍默认用 8 像素瓦片和单点采样。

OpenGL 可用 `--lighting-ui-replay=build/lighting-run` 在默认布局中回放菜单、图标和检查器操作。输出目录须为空或尚未创建。它将文件选择结果交给宿主的保存和打开操作，输出 `shaft.renderproj`、完整窗口 PPM 和同机位 8 像素单点、六点对照。场景时间在对照阶段冻结，流动序列以 60 Hz 演进一秒。回放还会把窗口放大到 2560×1440 再恢复 1280×720，要求系统支持相应窗口尺寸。日志记录实际图集状态、网格、字节数与不读回的呈现帧耗时。 后续输入回放覆盖灯雾和模型的跨区拖动、多选改色及资产拖放，另输出角色实例的 `model.renderproj` 和重开画面。层级菜单回放生成分组后的 `objects.renderproj` 和删除预设角色后的 `removed.renderproj`，操作方法见[层级与检查器](docs/WORKBENCH_GUIDE.md#层级与检查器)。

回放时保持窗口焦点。光束场景使用本次回放保存的 `shaft.renderproj`。输出包括两机位的 `cameras.renderproj`、曝光和区域的 `effects.renderproj`、两个动画实例的 `pair.renderproj`、以及关灯、改雾并移动遮挡物后的 `shaft-edited.renderproj`。可用 `--project=build/lighting-run/pair.renderproj --tick=30 --scene-snapshot=build/pair.ppm` 在新进程核对。迁移时连同资产根目录下的 `resources` 一起移动，从新根目录启动，让相对路径仍指向同一批文件。外部绝对路径不随项目迁移。

用 `--fog` 或 `--height-fog` 在单采样场景中开启均匀雾或指数高度雾。`--froxel-fog` 和 `--froxel-height-fog` 将相同的全局介质注入视锥网格，沿 Z 积分后合成。默认每 `8×8` 场景像素为一个瓦片，使用 64 个对数深度层。OpenGL 工作台的 **Scene Fog** 可调整线性雾色、消光、高度衰减、雾距及瓦片和切片数，并显示实际状态。体积计算或预算不可用时自动采用解析雾。Vulkan Viewer 在 `logs/engine.log` 记录实际模式、网格和图像字节数。`--local-fog-demo` 在材质球前启用带柔边和三维流动噪声的盒体、球体介质，使用 `--tick=0` 可固定初始形态。场景可在节点上配置局部 `FogMedium`，并与全局雾叠加。`--directional-fog-demo --shadow-cascades=3` 在方向光阴影场景中启用体积散射。工作台 **Scene Fog** 可设置方向光散射、全局反照率和各向异性，Vulkan 冒烟运行会移动遮光板。`--local-light-fog-demo` 在聚光灯场景中启用分簇体积散射并采样局部阴影图集。工作台可调每体素阴影灯预算，并查看实际阶段和有效瓦片数。在 Viewer 添加 `--froxel-fog-history` 可启用每视图体积历史，工作台可调反馈和子格抖动。图像预算包含介质、累计散射及启用时的双历史。雾覆盖天空、不透明表面与内建排序透明和加权粒子。工作台显示实际着雾的透明绘制数量。**Fog Slice View** 可在同一窗口查看消光、体素源项、累计散射和透射率，并选择深度层。用 **Fog GPU Timings** 读取介质与灯光注入、时域、沿深度积分及不透明雾合成耗时，样本会注明滞后帧数。Vulkan Viewer 可用 `--froxel-fog-timing` 将同一组耗时写入日志。玻璃按实际厚度区分出口后的雾和表面前的雾，折射输入继续取雾前的不透明快照。

在 OpenGL 工作台点击模型表面可选中射线命中的最近三角形所属网格。穿过几何空洞可以选中后方对象。正反面均可选，透明或遮罩贴图的透明像素仍按几何表面选取。隐藏网格和退化面不参与拾取。也可以在 Scene Hierarchy 中展开对象并选择网格。Material 面板默认使用 **Only this instance**。调整 Base Color 后，当前实例的变化会在下一帧显示在场景里。用 **Override** 固定当前值，**Reset** 恢复该项继承，**Reset Material to Asset** 清除该网格的全部覆盖。贴图的 **Clear** 表示显式清空。切换 **Shared asset** 可展开引用列表，检查受影响的场景对象后再改 Roughness。共享编辑会影响所有引用该资产且未覆盖对应项的实例，包括其他场景。模式保持到下一次手动切换。

在 Material 的 `map.baseColor` 下点 **Choose image**，选 `resources/textures/background.jpg`，观察当前网格换图，再撤销。基础色和自发光按 sRGB 读取，法线和 ORM 按线性数据读取。法线需要切线，自发光颜色和强度独立编辑，任一为零时均不发光。将 Workflow 设为 Metallic Roughness，在 `map.metallicRoughness` 下点 **Choose ORM**，遮蔽和金属粗糙度会一起更新，分别读取 R 与 G/B。各槽仍使用自己的 UV 和因子。

展开 **Sampler** 可调整 U/V 寻址、放大、缩小和 mip 过滤。用 Viewer Floor 尝试把 U 从 Repeat 改到 Clamp，再撤销检查木纹。该操作需要原文件字节仍与载入时一致。每次只处理一张图，切换选择后仍针对原目标。用 **Cancel image** 取消，目标消失、版本变化或文件加载失败时保留旧值。

glTF 导入保留各贴图的 UV0 或 UV1、放大缩小过滤、mip 过滤及 U/V 寻址。可用 `tests/fixtures/uv_sampler.gltf` 查看基础色的 UV1。glTF 2.0 和 GLB 2.0 支持 `KHR_texture_transform` 的缩放、旋转、偏移和坐标集覆盖。

在 Material 面板的 `uv.baseColor` 等参数中选择 UV0 或 UV1，设置 Scale、Offset 与 Rotation。旋转使用弧度。每个贴图槽的坐标设置可独立覆盖或重置。更改前检查缺失坐标集的提示。重导或挂接后缺少 UV1 的网格将暂时停用对应贴图，日志会列出对象、槽位与缺失坐标集。可在默认场景选择 Viewer Floor，将基础贴图的 Scale 设为 0.5、0.5，观察木纹放大，再撤销。该地板只有 UV0，选择 UV1 会被拒绝。

### 保存和重开网格与材质项目

1. 在 OpenGL 工作台选择 Viewer Floor，调整 Base Color，或用 Load Model 导入同一模型两次。分别在两个实例上检查共享粗糙度和独立颜色。位置重叠时可在层级里临时隐藏其中一个。
2. 等载入和换图完成，点 **Save project**，选一个 `.renderproj` 文件。看到 **Project saved** 后继续修改，再点 **Open project** 选择刚保存的文件，检查颜色、采样和覆盖标记是否恢复。也可先按[网格面板说明](docs/EDITOR_SELECTION.md)换材质、重算选中面的法线或隔离一个槽，再比较重开结果。重开成功会清空旧的撤销历史。导入节点改名或结构变动时会拒绝覆盖，匿名节点重排后会拒绝恢复。
3. 关闭后重启相同演示场景，不预载额外模型，直接 **Open project**。已导入的模型将按文档记录重建。若当前场景已有导入对象，只允许恢复同一组文档实例，不会按文件名猜测目标。

模型须可三角化。若模型中仍保留点或线段，请先转换为三角形或移除这些图元再导入。

只读写当前格式 `render-project-v4`（`effects 2`、`materials 3`）。旧格式不再加载。项目保存预设、模型实例、共享材质与实例覆盖、网格槽可见性、手动 LOD、材质绑定、法线与切线重算、几何共享关系、灯雾、节点父子关系与同级顺序、来源矩阵、变换和可见性。v4 的对象表还记录用户组。动画实例会恢复两个片段的采样时间、混合、播放配置和手动形变权重。已删除的模型或组不会在重开时从预设补回。可从工具栏新增、更新和切换机位，项目分别保存当前取景与各个机位。项目还记录背景、雾、曝光、调色、景深、镜头、遮蔽、反射、后处理和有序效果区域。槽显示顺序、工作台布局、设备采样和调试视图不写入项目。模型与图片仍使用原文件，项目内路径相对资产根目录，外部路径为绝对路径。移动项目时一并保留资产目录结构。仅打开可信项目。打开和保存同步校验引用，较大模型可能需要等待。若模型来源或目标不再匹配，原场景保持不变。缺模型或项目贴图时，文件菜单可查看来源，恢复原文件后可以重试。

**Undo** 和 **Redo** 操作宿主持有的最近 256 条命令。可在 `--pbr-grid-demo` 选取一个球，改变粗糙度观察高光，撤销后检查高光恢复。Shading Model 选择 Toon 后，内置前向着色器启用 MATERIAL_TOON 变体，可观察色阶和明暗分界变化。成功重导并调用 `Scene::refreshModel` 后，匹配实例的未编辑参数继承新基础值。C++ 调用方可用 `mesh.setMaterialOverride("roughness", .3f)` 写入，或用 `mesh.ensureMaterialInstance().overrides.reset("roughness")` 恢复单项继承。

用 `--glass-demo` 查看透过互穿玻璃的双色条纹。OpenGL 工作台可在 Scene Hierarchy 选择玻璃的网格，在 Material 面板调节 Transmission、Index of Refraction、Glass Thickness 与 Absorption。IOR 设为 1 时折射位移消失，增加厚度同时加深吸收并扩大非单位 IOR 的位移。实际多采样使用普通有序混合。Vulkan smoke 日志显示实际透射绘制数，`scene_transmission_gl` 与 `scene_transmission_vulkan` 检验颜色、深度及排序。

用 `--weighted-transparency-demo` 查看重叠粒子。OpenGL 工作台的 Material 面板可在普通透明材质上切换 Weighted Transparency，以对比加权近似和对象排序。玻璃保持有序透射，实际多采样和缺少浮点混合能力的帧沿用普通透明。Vulkan smoke 日志记录实际加权绘制数，`weighted_transparency_gl` 和 `weighted_transparency_vulkan` 对照顺序置换、背景透过率与常规透明回退。

两个后端共用场景 MSAA、Tone Mapping 和 FXAA。用 `--msaa=1`、`--msaa=2` 或 `--msaa=4` 请求场景采样档位，默认 1×。引擎先检查效果所需的深度与速度输入，再按附件能力协商实际档位。OpenGL 支持 MSAA 与雾效、AO、SSR、景深和快门运动模糊共用解析后的场景深度。SSAA、时域重建和不支持深度解析的后端仍可能回退到 1×。用 `--fxaa` 选择显示阶段的 FXAA High，也可用 `--fxaa-low` 选择 FXAA Low。用 `--exposure=1.35` 设置手动曝光，或用 `--auto-exposure` 启用每视口 HDR 测光。OpenGL 工作台可调整保留百分位、EV 上下限和明暗适应秒数，并显示实际测光方式。GL 4.2 使用全帧光栅平均。用 `--filmic` 选择带白点的 Filmic 曲线，用 `--display-dither` 开启窗口输出抖动。工作台可切换这两项并调整 Filmic 白点。`--scene-grade` 加载一组可见的白平衡、对比和高光设置。工作台的 Scene Grade 可编辑 RGB 倍率和颜色轮 EV，并显示实际使用的 3D LUT 或 2D 图集。用 `--depth-of-field` 开启单采样景深，或用 `--lens-effects` 试用暗角、色差、畸变和颗粒。工作台可调整焦距对应的传感器高度、对焦距离、光圈和镜头参数。打开 Volumes 面板后添加全局或局部 Volume，捕获当前场景与显示设置，并逐组选择 Inherit、Blend 或 Bypass。更高优先级后应用，同级按列表顺序。Save profiles 和 Load profiles 使用本地 UTF-8 文本配置。面板底部报告当前实际阶段。

调用方先通过 `ShaderLibrary::registerPass` 描述全屏技术，再调用 `Renderer::registerDisplayEffect` 提供效果 ID、阶段、优先级、技术和参数。每阶段优先级由小到大，相同值按登记先后执行。重复 ID 拒绝登记。同一个 ID 可用 `enableDisplayEffect` 切换，或用 `unregisterDisplayEffect` 停止调度。

片元着色器从 `screenTexture` 读取当前阶段的线性颜色并写入同域 RGBA。引擎提供 `effectSourceExtent` 和 `effectDestinationExtent` 像素尺寸。声明 `SceneDepth` 时用 `effectSceneDepth` 采样内部场景深度，声明 `ExposureState` 时用 `effectExposureState` 采样当前 1×1 曝光状态。每个效果须为程序反射中使用的业务 float 和 vec3 参数提供完整值。输入缺失或热替换后参数不再完整时沿用上一级输出。编译失败时保留上次成功发布的程序。效果卸载会从此 Renderer 的帧图中移除对应 Pass。

`viewer_grade.frag` 提供 RGB 增益加偏移示例，参数为浮点 `gradeGain` 和三分量 `gradeBias`。启用 `VIEWER_GRADE_DEPTH` 变体时同步声明 `SceneDepth`。CTest `registered_display_effects` 用 OpenGL 和 Vulkan 验证以上行为。

使用 `--smaa` 开启 SMAA 1x。OpenGL 工作台的 Display anti-aliasing 可选择 SMAA 1x，SMAA view 可查看合成结果、边缘或混合权重。

两个 Viewer 接受 `--render-scale=0.67`。OpenGL 工作台的 Render scale 调整场景目标倍率并分别报告 Scene / Display 尺寸。显示抗锯齿和工作台 UI 继续在显示网格上运行。

用 `--dynamic-resolution --gpu-budget-ms=16.67 --min-render-scale=0.5` 开启动态分辨率，`--render-scale` 在此模式下是上限。工作台可切换 **Dynamic resolution**，并读取 GPU 时间、目标倍率及实际场景和显示尺寸。GPU 计时不可用时沿用固定倍率。关闭动态模式恢复 `--render-scale` 对应的尺寸。

两端 Viewer 均可加 `--jitter-sequence` 观察投影抖动。固定镜头、保持默认 1×，在高对比轮廓上观察八帧重复的覆盖变化。各位置相对稳定网格的水平和垂直位移绝对值均小于半个渲染像素，此开关单独展示当前采样，尚无时域混合。

在任一 Viewer 加 `--taa --msaa=4`，或在 OpenGL 工作台先选 4× 再将 **Upscaler** 设为 **Native TAA**。时域模式下场景实际为 1×，使用八帧抖动，在 HDR 域累积颜色。切回 **Spatial** 后恢复所请求的场景采样。

用 `--taau --render-scale=0.67` 或在工作台选择 **TAAU**，可以在显示网格上重建并累积场景，随后在该网格执行 Bloom、无深度镜头效果和显示处理。场景与显示同尺寸或显示历史目标不可用时使用 Native TAA。工作台和 Vulkan 标题报告实际方式与回退原因。

`--upscaler=spatial|taa|taau|fsr|dlss|xess` 可显式选择放大方式，也能覆盖 `--taa-demo` 的默认选择。Windows x64 Vulkan 可选部署 [FSR、DLSS Super Resolution 和 XeSS-SR](docs/VULKAN_UPSCALERS.md)。厂商方式不可用或失效时使用 Native TAA，随后仍有当前场景颜色可用。窗口标题和工作台分别报告请求、可用性、实际方式和回退原因。

用 `--scene=windtide` 检查静止画面时，保持相机不动并等待历史建立后再连续渲染 16 帧。原生 TAA 和 TAAU 在稳定区域等权合并最近 8 个抖动位置，权重图显示 7/8。相机移动、切镜和可见内容变化会使相关历史失效。抖动输入仍会跳动，水面等真实动画也会变化，请在 `final` 下观察静止建筑的轮廓。完整周期的额外历史按需分配，每个输出像素 72 字节（1920×1080 约 142 MiB）。

时域模式下用 **Temporal view** 切换诊断，两个后端也可用 `--taa-debug=jitter|velocity|reprojection|rejection|clip|weight` 选择其中一项（例如 `--taa-debug=weight`）。`final` 返回常规显示。抖动输入和重投影图使用当前曝光；速度图中静止有效表面为中灰，每帧向右、向上各移动 8 场景像素时红、绿分别达到 1。裁剪差值逐通道显示 `|差|/(1+|差|)`，权重直接显示为灰度。拒绝图中，蓝色表示没有上一帧反馈，黑色表示背景，黄色表示运动无效，橙色表示中心与最近前景分层，红色表示回查越界，青色表示前深度缺失或不符，绿色表示实际使用了历史颜色（包括静止轮廓的覆盖率累积），紫色表示所需阶段不可读。重投影图只显示几何回查结果。静止边缘即使在该图中为黑，也可能在拒绝图中为绿，可切换到权重图确认实际混合比例。

用 `--taa-demo` 打开固定的时域测试场景，可与 `--backend=vulkan` 和 `--taa-debug=rejection` 等参数组合。上半部是静止的斜细线，下半部的栅栏沿水平方向匀速往返，宽边后方会露出棋盘。按 **F6** 暂停或继续，暂停时 **F7** 前进一步，**Home** 跳回起点，**F8** 在两个镜头位置间切换。动画每次绘制前推进一个固定步，与实时帧率无关。进入或退出暂停、单步、跳回和切镜时，首帧采用当前重建；保持暂停时标题显示当前 tick，姿态固定，后续采样继续收敛。OpenGL 工作台修改材质参数、替换地面贴图或恢复材质后，下次渲染也重新开始累积。

OpenGL 面板的 `Frame MSAA` 显示当前帧的请求与实际采样数；当前帧没有 HDR 输出时隐藏该行。Vulkan 窗口标题仅在取得 HDR 输出时更新，遇到空帧会保留原有标题。发生降级时，两端都会显示原因，例如雾效需要单采样深度、附件不支持请求的档位、创建多采样目标失败，或此前的 resolve 失败。AA 基准在 `sceneSampleFallback` 字段记录相同原因。

用 `--bloom` 开启自发光光晕。两个 Viewer 的默认场景都包含橙色自发光样例，各点光源也配有同色的自发光灯体。OpenGL Viewer 可在编辑面板单独切换 Bloom、调节强度，并与其他后处理效果组合。场景树中移动灯体时，对应点光源也会移动。

在 OpenGL Viewer 的 Post-processing 中勾选 Bloom，使用 `Bloom source` 选择材质发光遮罩或 `Scene highlights`。后者以曝光前场景亮度选取光晕，调高 `Luminance threshold` 会减少贡献，`Knee half-width` 控制阈值两侧的平滑过渡。切回遮罩可恢复材质自发光光晕。

在 OpenGL Viewer 的 Post-processing 中选 Radial。关闭 Bloom 并固定镜头，先将 Radial strength 调为 0 观察原图，再调到 1 并移动 Radial center UV。每个像素沿指向中心的线段取样，亮物体的拖影向远离中心的一侧延伸。中心坐标以左下为 (0, 0)、右上为 (1, 1)。默认中心为 (0.5, 0.5)，默认强度为 0.3。

选择 Ripple 并勾选 `Pixel ripple`，将波源 UV 放在亮物体边缘，按 `Restart wave`。圆形波前从中心以 `Wave speed (px/s)` 向外传播。振幅和波长以输入纹理像素计，位移在 `Wave radius (px)` 处衰减至零。把振幅调为 0 可对照原图，取消勾选可返回旧 UV 波纹。

面板的 `Requested HDR` 显示当前设置为下一帧选择的处理顺序。例如勾选 Bloom、强度大于零并选择 Radial 时显示 `Scene -> Bloom -> Radial`。将 Bloom 强度调到零后，勾选状态保留，顺序变为 `Scene -> Radial`。发生资源或着色器故障时，渲染器仍会回退到最后一个有效 HDR 输出。

在 Radial 下勾选 `Pixel filter` 可按渲染目标像素控制拖影。内半径以内保留原图，内外半径之间平滑加强，外半径以外使用完整长度。`Max length (px)` 限制最远采样点的位移；同样的像素距离在宽屏的水平和竖直方向上含义相同。`Source weight` 为 1 时保留原色，为 0 时只取偏移样本的平均值。可选 4、10 或 16 个偏移样本；取消勾选即返回原有十点径向模式。

启用 Vulkan 的构建会注册双后端像素对照和 Vulkan Viewer 冒烟测试。运行 `ctest --test-dir build/vulkan -C Release --output-on-failure` 时，Vulkan Loader 需要能定位 SDK 的 Khronos 验证层。

从仓库根目录运行 `.\build\vulkan\tests\Release\backend_render_parity.exe --measure-aa` 做短测（每档预热 5 帧、测量 15 帧），或改用 `--measure-aa-stable`（预热 30 帧、测量 120 帧）。两种模式均在 1280×720 的同一离屏场景测量 OpenGL 和 Vulkan。每行列出请求档位、实际场景采样数、FXAA 实际状态、附件估算字节与有效样本数。`buildConfig` 记录构建该基准时的 CMake 配置名（如 `Release` 或 `RelWithDebInfo`）。配置名为空时显示 `unspecified`。

同一程序使用 `--measure-radial` 可对比关闭径向模糊、旧十点核和全分辨率像素滤波 4/10/16 点。每档预热 30 帧、测量 120 帧，固定 1280×720、1× 场景采样、关闭 Bloom 和 FXAA、开启色调映射。镜头中心为 (0.5, 0.5)，强度为 0.3，像素模式使用 48 px 长度上限和 0.5 原色权重。`Radial GPU` 行的中位数、P50 和 P95 覆盖整帧离屏工作负载，可与同后端的 `off` 行比较。

运行 `ctest --test-dir build/vulkan -C Release -R spatial_aa_reference -V` 可复现空间抗锯齿画质对照。测试沿用同一相机和曝光，先以每轴 4× 渲染，再在线性 HDR 中做面积平均后进行 Tone Mapping。对比报告包含斜边、细杆和字形探针相对参考的显示亮度 RMSE，以及匀速移动的栅栏在固定探针处的亮度方差。

快门验收可从仓库根目录运行 `build/vulkan/tests/Release/backend_render_parity.exe --capture-shutter build/shutter-evidence`。OpenGL 从同一夹具导出速度和 HDR 预览 PPM，也写入 `measurements.csv`。目标须为空目录。速度图的红、绿分别表示水平、向上位移，蓝色表示速度大小，黑色标记无效像素。CSV 给出探针所在位置、每帧像素位移和由快门时长换算的全轨迹宽度；遮挡会影响可见拖尾。


在启用 Vulkan 的构建中，运行 `backend_render_parity.exe --measure-taa` 会用同一组静止细线、移动栅栏和棋盘比较 1× 场景关闭及开启原生 TAA 的成本。每档重放相同 tick，预热 30 帧、测量 120 帧。四行 `TAA GPU` 报告 1280×720 离屏场景至色调映射的 GPU 毫秒数，窗口呈现位于查询之外。

普通 parity 也在 97×61 运行同一回放。预热 8 帧后测量 16 帧：静止细线的 8 个探针与每像素 32×32 子样本的解析覆盖参考比较线性 HDR 均方根误差；移动边沿按物点的屏幕位置双线性采样，报告总体亮度方差。棋盘露出后，另计重建亮度超过同帧当前值 0.05 的帧数。加 `--capture-taa <目录>` 可导出两个后端各 25 张连续 PGM 灰度图（0–23 为平移，24 为切镜首帧）。请使用新的目录或空的 `gl`、`vk` 子目录。图像以灰度 `(Y/(1+Y))^(1/2.2)` 编码供观看，数值指标直接读取线性 HDR。

使用 `--measure-bloom` 可测量当前自发光遮罩 Bloom；相同参数也便于和优化前保存的基线对照。在 1×、2×、4× 请求下分别关闭和开启 Bloom，强度固定为 1，沿用同一场景、色调映射和 30/120 帧窗口。比较同一后端、相同 `actual` 档位两行的全帧 GPU 时间与 `peakLeasedPoolBytes`（含色调映射目标）。`sceneBytes` 包含常驻单采样附件及额外 MSAA 附件。其中 `resolvedMaskBytes` 是单采样自发光遮罩的估算字节数，关闭 Bloom 仍保留；`extraMsaaBytes` 是实际多采样目标的两个颜色附件与深度模板合计。两列已计入 `sceneBytes`。这些数字按纹素格式与样本数估算。

基准开头的两行 `AA device` 分别记录当前 OpenGL 上下文和所选 Vulkan 物理设备的名称、API 主次版本和驱动描述。OpenGL 保留实现返回的版本字符串；Vulkan 保留驱动名称、描述和厂商编码的原始版本号。`reportedApi` 在 Vulkan 行表示物理设备支持的版本，应用当前请求 Vulkan 1.3。

设备行还列出二维纹理最大边长（纹素）和可同时写入的颜色输出数。它们是设备上限；具体 HDR 附件能否按指定格式、尺寸和 MSAA 档位分配，由对应资源的能力查询和实际创建结果决定。

常规 parity 和两种 AA 基准都输出 `Scene attachment support`。每个后端按 1×、2×、4× 分别列出场景 HDR 颜色及自发光遮罩共用格式 `RGBA32_Float` 与深度模板格式 `D24_UNorm_S8_UInt` 的查询结果。1× 查询包含采样用途，颜色还用作 resolve 目标。多采样颜色用作 resolve 源。两列均为 `yes` 时该档通过附件能力检查，实际渲染档位见测量行的 `actual`。

`Compute limits` 行按 X/Y/Z 顺序列出单次 dispatch 的最大工作组数和每组的最大局部尺寸。选择局部尺寸时，三个维度的乘积还必须满足 `maxInvocationsPerGroup`。OpenGL 上下文缺少计算着色器支持时显示 `unavailable`。这些数据供设备诊断使用，当前 RHI 尚无 dispatch 命令。

GPU 查询包围 `renderFrame`，覆盖场景与显示处理。完整窗口输出以毫秒计的中位数和最近秩 P50/P95。如果某个测量帧未能启动查询，输出有效样本数和 `GPU timer unavailable`，省略该档时间统计。已启动的查询若读回失败，或耗时为负数、非有限值，基准会报错退出。对比时记录显卡、驱动和构建配置；逐帧查询读回的离屏耗时不能直接换算为交互式 Viewer 帧率。

### 异步载入模型

OpenGL 和 Vulkan 工作台均可通过 **Load Model** 选择文件。读取与解码在后台进行，上传期间显示本次已提交的字节数。可用 **Cancel Import** 取消，取消或失败后用 **Retry Import** 重试。旧实例在新模型挂接后仍保留。工作台完成导入后可撤销整次挂接，重做恢复同一实例。两端启动时均可传入不含空格的路径，例如 `example.exe --backend=vulkan --model=tests/fixtures/packed.gltf`。相对路径从项目根解析。指定 `--no-ui` 可仅显示场景。

工作台默认使用键盘和鼠标。在「窗口与呈现」中勾选「手柄导航」后，当前会话才会查询手柄。未连接设备时仍可热插拔。若系统手柄服务初始化失败，工作台会取消勾选，保留 GLFW 错误日志，重新勾选即可重试。

在 **Window presentation** 中可以设置垂直同步与帧率上限。也可用 `--vsync=on` 或 `--vsync=off`，以及 `--fps-limit=120` 启动。帧率上限为 0 时不限帧。Vulkan 显示实际呈现模式，OpenGL 显示传给 GLFW 的请求间隔。

用 `--model-smoke` 在默认场景检查首笔上传后取消、重试及可见项增加。重试时十个订阅共用一次模型解码和一次几何上传，只有场景订阅执行挂接。用 `--model-close-smoke` 在上传期间退出并检查取消事件。两者分别独立运行，可配合 `--backend=vulkan --vk-validation`。关闭时会等正在运行的文件解析与已提交的上传结束。

## 当前能力

- OBJ、FBX、GLB、GLTF、DAE 模型导入。
- 外部贴图与 GLB embedded texture 加载、纹理缓存、模型缓存。
- `ModelAsset / MeshAsset / MaterialAsset` 资源拆分及节点层级变换保留。
- metallic-roughness PBR、旧式 specular-gloss 材质近似转换。
- HDR 环境贴图、irradiance map、prefiltered environment map、BRDF LUT。
- 方向光阴影、分簇局部照明和固定数组回退。点光和聚光灯可共享局部阴影图集。
- HDR、Bloom、Radial Blur、Afterimage 残影、Ripple。Bloom 独立开关。使用 `Afterimage` 选择屏幕残影，使用 `ShutterBlur` 选择按速度与快门时间计算的运动模糊。
- 工作台的 Shutter Blur 用曝光秒数与单侧最大像素半径控制运动轨迹。使用单采样并关闭抖动和原生 TAA 后，移动相机或场景对象即可观察效果。开启原生 TAA 时，Afterimage 和快门均旁路；FXAA 与 SMAA 可作为原生 TAA 的后续显示滤波选项。
- 动态窗口 resize、实时投影宽高比和 RenderTarget 统一资源管理。
- ImGui 模型/贴图选择、光源参数和后处理选择。

详细架构、渲染流程和后续路线见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。
