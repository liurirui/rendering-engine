# 项目变更记录

本文档用于记录每一次提交具体改动了什么功能、修复了什么问题、调整了什么架构，以及这些改动的原因和影响范围。

## 验证外部超分失败回退与自动切档

- 在渲染器的外部放大边界模拟初始化和派发出错，验证正常入口在同一帧发布原生 TAA，并在重试时重置厂商历史。实际读回原生 HDR 结果，模拟错误不代表厂商运行库出错。
- FSR、XeSS 和 DLSS 的 Vulkan 定向回归用实际 GPU 计时触发动态切档，检查显示尺寸、线性 HDR 输出和历史重置，并支持导出切档结果。

## 接入外部超分透明响应遮罩

- 帧图用场景网格的单通道 R8_UNorm 附件记录当前可见透明物体的保守包围区域。FSR 按抖动后的光栅网格读入响应值，XeSS 按稳定网格采样。响应目标可随同一帧的显示图和速度图导出。
- 定向回归检查空遮罩、出现及移出画面的透明对象，并核对使用遮罩时两家 SDK 仍发布真实 HDR。

## 接入 Vulkan DLSS Super Resolution

- 可选接入 NVIDIA DLSS SDK 310.9.16，通过 NGX 查询实例、适配器、设备扩展和 Super Resolution。用 SDK 返回的标称尺寸创建特性，逐帧提交实际输入矩形。
- NGX 可在 GENERAL 中清除输出。帧图声明该纹理的传输目标用途，同步 Vulkan 清除和 Compute 访问，支持后续采样和直接 HDR 读回。
- RTX 3080 实际派发 DLSS。读回覆盖 0.67 和 0.5，验证切镜、0.10 同帧回退及恢复，另跑 Vulkan Viewer 三种显示尺寸。AMD 与 Intel 适配仍通过同一提交链回归。

## 接入 Vulkan XeSS 时域放大

- 可选加载 XeSS SDK 3.0.2 中的 XeSS-SR 2.0.2，查询 Vulkan 扩展和设备特性。输出保留场景 HDR 格式，帧图以可读写的覆盖访问准备首帧和后续帧。按 SDK 报告的输入尺寸区间选择或复用质量档，超出支持范围时同帧回到 Native TAA。
- 外部放大方式根据实际倍率计算 Halton 相位数，原生 TAA 与内建 TAAU 保留八相位序列。XeSS 使用低分辨率输入中的反向像素运动、设备深度和 Vulkan 抖动坐标。
- RTX 3080 验证 0.67 与 0.5 的实际 XeSS 输出、0.10 回退、切镜及恢复。对照 FSR 的 HDR 和速度读回，运行共存配置及 Vulkan Viewer 的窗口尺寸变化。

## 接入 Vulkan FSR 时域放大

- Windows x64 可选接入 FidelityFX SDK 1.1.4。设备创建时按需启用 FSR 的着色器和布局特性。修正该 SDK 的 Vulkan 亮度历史格式声明后，从源码构建并部署运行库。
- RenderGraph 在同一 Vulkan 命令缓冲中准备场景纹理和显示尺寸输出，按实际写入结果选择原生 TAA 或 FSR。视图独立保存 SDK 历史，切镜或切档时重置，显示尺寸变动时延迟回收旧上下文。
- RTX 3080 运行 3.1.4 实际派发，验证 0.67 比例、0.5 切档、显式重置和 1.0 回退，读回 HDR 和有方向的场景像素速度。Vulkan Viewer 冒烟覆盖三次显示尺寸。透明响应贴图暂未接入。

## 接通直方图测光与光栅回退

- 测光阶段从线性 HDR 计算 log2 亮度。Compute 路径逐帧清零、按工作组原子累加，再归并直方图。存储图像能力或输入用途不足时，使用逐级光栅降采样，保留奇数尺寸边缘的实际像素计数。
- 两条路径输出 1×1 亮度、像素数与瞬时目标曝光。双后端对照 CPU 逐桶验证连续两帧，并检查光栅结果。OpenGL 4.2 用例关闭 Compute 入口，运行完整回退。

## 接通可写图像到全屏采样

- RHI 支持单采样二维可写图像与单 mip 绑定，按后端探测格式、反射资源类型并校验访问。OpenGL 按消费者发出 image access 或 texture fetch 屏障并恢复宿主图像单元。Vulkan 按 mip 记录 GENERAL 中的读写访问，即使布局不变也同步，片元采样前切换可采样布局。
- 双端帧图在 17×13 视图写入、原地改写后全屏采样并读回边缘像素。调整为 11×7 后验证非零 mip、销毁重建，以及格式、范围与绑定拒绝分支。纯 Storage 图像在初始上传并生成 mip 后可直接进入计算读取。

## 用 Compute 生成非索引间接绘制命令

- RHI 缓冲区可同时声明 Storage 和 Indirect。帧图在计算写入之后按字节范围准备间接读取，Vulkan 使用 DRAW_INDIRECT 与 INDIRECT_COMMAND_READ，OpenGL 使用 command 屏障。
- 双端用 GPU 生成三角形绘制命令，在真实颜色附件验证像素。测试同时覆盖命令用法、范围、对齐、图形阶段限制，以及 OpenGL 宿主绑定恢复。OpenGL 在删除当前 RHI 程序前先解除或替换绑定，避免间接绘制结束后的 Compute 恢复失效程序。

## 按字节范围调度 Compute 缓冲区

- RenderGraph 根据导入范围与阶段声明切分字节区段，复用纹理路径的内容版本、生产者依赖与裁剪。缓冲区单独记录前后访问，在阶段执行前按区段录制 RHI 屏障。图按执行顺序拒绝覆盖已声明读回的字节。
- CPU 回归覆盖重叠范围、错误导入、提前声明消费者、未初始化输入以及部分失败。OpenGL 和 Vulkan 的两次序列派发及最后的 HostRead 通过图调度，读回结果和哨兵仍逐项匹配。

## 接入计算着色器变体与热重载

- ShaderLibrary 可注册带 SSBO 契约的计算阶段，按阶段名称与规范化宏集合缓存管线。文件加载和热重载复用现有路径。编译成功后发布新管线，失败时保留最近一次成功的快照。宏注入和 Vulkan 顶点入口改写共用版本指令定位，支持 GLSL 文件头的空行与注释。
- OpenGL 和 Vulkan 回归通过文件注册和加载两个工作组变体，验证文件缺失或新绑定与反射不一致时保留旧管线。恢复源码及绑定后连续派发新旧管线并读回新源码写入的值。

## 接通 Vulkan 同队列 SSBO 派发与同步读回

- Vulkan 在当前设备上优先选择同时支持图形、呈现和计算的队列。计算管线用 shaderc 编译 GLSL，经 SPIR-V 反射校验工作组尺寸、SSBO 范围、绑定和读写声明，使用独立绑定点与帧内描述符。
- 按字节范围录制 Vulkan 同步屏障，等待帧 fence 后读回。OpenGL 对最后一次计算访问为读取的缓冲区同步执行 HostRead 屏障，以便读回更早的写入。
- 两个后端共用 17 元素的序列夹具，对照中间结果、最终结果和哨兵。Vulkan 额外检查访问声明不一致、未启用的 SPIR-V 能力、未提交读回和录制中销毁管线，并启用同步校验。后续接入帧图与可写图像。

## 打通 OpenGL 存储缓冲区 Compute 读写

- 新增 RHI 存储缓冲区、独立计算管线、字节范围和访问转换。OpenGL 反射工作组及绑定，按能力检查调度，按后续访问控制屏障。Viewer 优先请求 4.3，保留 4.2 图形回退。
- SSBO 回归连续两次变换 17 个元素并同步读回，验证偏移对齐、范围、绑定与图形阶段限制，并检查派发及绑定错误后的宿主 SSBO 状态恢复。Vulkan 派发和帧图同步待后续接入。

## 根据延迟 GPU 时间调整场景分辨率

- 增加动态分辨率开关、GPU 预算和最低倍率。Renderer 只读取已完成计时，用滑动窗口、双阈值和冷却控制倍率。显示及工作台继续使用物理窗口尺寸。
- 用确定性样本检查升降档、无效测量、阈值区间和冷却；双后端通过真实 GPU 样本触发场景网格切档并检查历史重置。计时不可用时回退到固定倍率，取消失败的切档时保留原网格及历史。

## 新增双后端非阻塞 GPU 帧计时

- OpenGL 与 Vulkan 在渲染阶段之外录制起止时间戳，按提交顺序取出完成区间的毫秒值。待取槽位用尽时跳过计时，保留原有同步诊断入口。
- 验证四个槽位、主动丢弃、标签顺序及复用。OpenGL 保留宿主查询缓冲区绑定，Vulkan 未提交的批次无读回结果。

## 统一放大帧数据并报告厂商模式降级

- 使用统一的帧图输入和 HDR 输出尺寸描述场景重建，让 Viewer、工作台及帧结果报告请求、实际方式和可用性。当前外部模式共用 Native TAA 回退，保留最终回退到 Spatial 的原因。
- 验证常规 Renderer 入口对 FSR、DLSS 和 XeSS 的实际降级，以及 Vulkan Viewer 的 CLI 入口。OpenGL 注入 Native TAA 发布失败，仍呈现同帧空间结果。

## 补偿 TAAU 的材质和边缘细节

- 按实际场景和显示尺寸选择有界的负 mip 偏移。内置材质的前向、速度和法线阶段用一致的遮罩。显示尺寸 HDR 在反馈之后施加四邻域锐化并限制过冲。
- 双后端通过分色的 mip 夹具检查颜色、深度、速度有效位和法线有效位，并按实际邻域值核对锐化。原生 TAA 及无世界键的空间回退保留原采样方式。

## 在显示网格重建时域颜色

- TAAU 在低分抖动场景中重建当前颜色，使用显示网格保存颜色、正向深度和反馈。刚体速度、深度源和抖动仍以场景网格为准。无深度后处理保留显示尺寸的 HDR 重建。
- 同尺寸请求或显示历史目标申请失败时尝试场景网格 TAA。重建仍不可用时保留当前 HDR 候选并报告最终降级原因。切换网格或重建方式会重新开始反馈。两个 Viewer 支持 `--taau`，工作台显示请求和实际方式。
- 双后端覆盖深度与速度网格、回查边界、透明反应、同网格倍率、切档和切镜。OpenGL 注入显示历史附件分配失败，验证同帧回退及恢复。

## 分离场景网格与显示网格

- Renderer 根据显示尺寸和每轴倍率申请场景网格。深度、速度、光栅抖动及镜头阶段使用场景像素，显示面积和相机宽高比保持独立。两个 Viewer 支持固定倍率，OpenGL 工作台分别报告两项尺寸。
- Tone Mapping 在显示尺寸上双线性采样线性 HDR，显示 AA 和诊断沿用显示网格。目标分配失败时沿用上次有效尺寸对，并在后帧重试。实际网格改变时重新建立历史。
- 双后端以 97×61 → 65×41 验证深度反投影、历史边缘拒绝诊断和显示输出，覆盖同网格请求与原生恢复。OpenGL 注入场景附件分配失败，Vulkan Viewer 用实际窗口和交换链验证 0.67 倍率。

## 导出快门验收的速度图与像素轨迹

- 增加测试程序的 `--capture-shutter` 入口，将 OpenGL 夹具的速度附件、HDR 预览和探针读数写入空目录。覆盖横移、旋转扇叶、纯相机偏航、切镜和 30/60/120 FPS 对照。
- 七组图像及 CSV 已通过实际导出校验。固定秒数快门在三个帧率下均读得 11.99 px 的全轨迹，切镜首帧速度无效且宽度为零。

## 明确并验证快门和抗锯齿的有效组合

- 请求原生 TAA 时旁路 Afterimage 和快门，显示阶段仍可选 FXAA 或 SMAA。并用两种诊断时显示 TAA 诊断。快门在旁路帧记录姿态，速度附件只在快门满足渲染条件或其他阶段显式需要它时生成。
- 双后端验证原生 TAA 的 1× 协商、FXAA/SMAA 串接、诊断优先级、快门旁路和恢复。工作台分别显示实际 MSAA 与下一帧 HDR 请求，滑块归零时显示旁路原因。组合矩阵记录透明度、抖动和 UI 的参与范围。

## 区分快门模糊中的近层扫过和远层渗色

- 静止表面在 3×3 邻域内以视深和速度选择可扫过中心的近层。较远的表面受深度衰减限制，透明覆盖区保留当前颜色。局部估算使用单层可见深度，偏离采样轴的近层种子也计入颜色采样上限。
- 双后端验证横移面板从 0.75 提升到 2.38636 的贴边背景仍与 0.75 的静止区域分离，验证透明面板排除、固定相机的旋转扇叶及固定位置的相机偏航。旋转探针的位移与独立投影一致。

## 增加 SSAA 空间画质参考

- 固定相机从 256×256 线性 HDR 以 4×4 面积核回采样到 64×64。双后端验证平场归一、字形半像素覆盖，并比较 1×、FXAA Low/High 与 SMAA 的静态探针误差及移动栅栏亮度方差。
- 参考由独立 Release CTest `spatial_aa_reference` 执行。静态 RMSE 依次为 0.222401、0.192259、0.218693、0.143812，双端一致。

## 增加 SMAA 1x 和阶段预览

- Tone Mapping 后增加感知亮度边缘检测、轴向和对角查表计算、线性显示颜色的邻域混合。工作台可查看边缘、权重和最终合成，CLI 支持 `--smaa`。缺失资源或 Pass 输出时回退到同帧 Tone Mapping。
- 固定 SMAA 2.8 查找表的来源和许可，验证 PNG 保留了上游每个通道的值与行顺序。双后端的斜边、细杆输出变化和权重峰值分别为 0.233887、0.233429、0.349238；OpenGL 注入权重目标分配失败后验证回退与恢复。

## 增加 FXAA 低档和高档

- 显示阶段的 FXAA High 延用原八步搜索和亚像素强度。FXAA Low 使用四步搜索，提高低对比早退门槛，并减小细线上的亚像素混合。工作台可直接选档，CLI 支持 `--fxaa-low`，`--fxaa` 仍选择 High。
- 两套 Release 构建通过，默认 CTest 2/2，Vulkan 配置中的 FXAA、快门和 Viewer 冒烟定向 CTest 3/3。双后端的低档均保留平色，边缘探针对关闭和高档的最大颜色距离分别为 0.450 和 0.224。

## 按曝光时长和像素半径渲染快门模糊

- 单次 HDR gather 使用稳定 UV 速度、同视口帧间隔和当前场景深度。工作台按秒设置曝光和单侧像素上限；按视深与邻点运动轨迹排除无关颜色。着色器随 resources 更新。
- 首版使用未抖动的 1× 场景。透明包围区、背景、无效速度与零速度保留当前颜色；首帧、切镜、无可用时钟间隔或所需附件不可用时沿用已有 HDR。单层深度无法恢复遮挡颜色。
- 双后端用相机等速移动的场景验证 30、60、120 FPS 的 6 px 半径及 2 px 上限，并验证 0.6 px 上限跳过 1 px 邻点。用例同时覆盖首帧、切镜、零速度、不推进时钟及抖动回退。

## 将原有 HDR 残影迁移为 Afterimage 预设

- 同屏坐标的跨帧混合以 Afterimage 在工作台和 Vulkan 示例中独立列出。旧 C++ 枚举 MotionBlur 及预设整数值仍选中相同的 HDR 历史混合，并沿用隐式 Bloom。
- 默认和 Vulkan Release CTest 分别通过 2/2、4/4。OpenGL 与 Vulkan 在新旧名称之间切换后都读得线性 HDR 红值 0.1，镜头更换时恢复到当前帧的 2.0。

## 在设备队列成功提交后启用对应视口的帧历史

- Renderer 按视口保存渲染批次凭据，未提交的录制使下帧从当前颜色和首个抖动相位重新开始。Vulkan 在 acquire 前分配凭据，队列接受命令后确认。OpenGL 沿用即时提交，GPU 资源继续按 fence 退休。使用旧 RHI 二进制接口的宿主需要重编。
- 默认和 Vulkan 配置 Release CTest 通过 2/2、4/4。验证丢弃批次、跨视口、同批重复绘制和后续提交恢复；模拟凭据分配失败后同一 Vulkan 上下文成功提交两批，验证错误增量为零。

## 量测原生时域重建的收敛、运动与遮挡序列

- 固定回放按子像素参考测静线误差、随动物点亮度方差和露出棋盘的残影帧数。支持导出双后端切镜序列、离屏 GPU 计时；测试包含提交后立即释放视口。
- 默认/Vulkan Release CTest 2/2、4/4。双端静线 RMSE 0.391659→0.259093，移动方差 0.259815→0.258767，露出 14 帧中额外亮残影 0 帧。首个露出帧注入零深度与 NaN 均按预期报错。计时四档各收齐 120 帧。

## 按透明覆盖与高光突变调整原生时域反馈

- 当前和前次成功反馈均保留透明包围矩形。重投影命中透明区域时最多混入 1/8 历史；明暗突变按裁剪前后较大的相对亮度差降低反馈。分离网格之间也可能保守限权。
- Release CTest 默认 2/2、Vulkan 4/4。双端透明内外回查为 0.125/0.4375，灰度 1→9 权重 0.463135。回查误用当前 UV 的变体在新增断言失败。

## 加入可重复的时域回放场景与失效操作

- 两个 Viewer 通过 --taa-demo 回放静止细线、移动栅栏及遮挡棋盘。暂停、单步、跳播、切镜和工作台材质编辑显式中断旧历史。快捷键边沿按每帧原始状态更新。
- 双配置 Release 构建与 CTest 通过（2/2、4/4），双后端验证捕获切换、回放 tick 与重置首帧。两份窗口录像各含八个画面，物理快捷键仍缺直接操作证据。

## 提供原生时域抗锯齿的逐阶段诊断视图

- 两个 Viewer 可查看抖动输入、速度、重投影、拒绝原因、裁剪差值及历史权重。诊断仅参与显示候选；绘制或结束失败仍能呈现常规显示并推进有效历史。
- 默认与 Vulkan 配置的 Release CTest 通过 2/2、4/4。双端读回六种视图，OpenGL 注入目标、绘制和结束故障，Vulkan 拒绝视图 smoke 呈现 7 帧。

## 将原生时域抗锯齿接入场景和显示

- 两个 Viewer 支持 --taa，工作台可单独选择原生 TAA 与场景 MSAA。渲染器保留宿主采样请求，采用 1× 和八帧抖动完成稳定重建，保留当前透明度，并让泛光、镜头效果和最终显示使用可用场景输入。
- Release CTest 默认 2/2、Vulkan 配置 4/4。双端验证移动边缘配对、切镜、恢复 4× 和不同相位的遮罩光晕。GL 验证失败帧的原始 Bloom 全图，Vulkan TAA smoke 呈现 7 帧。

## 导出最近前景的速度和前后视深度

- 按需在光栅 3×3 邻域选择最近表面，一次获取该处的稳定 UV 速度、预期前深度和当前视深度。原始运动仍可独立读取。
- Release CTest 默认 2/2、Vulkan 配置 4/4。双端验证移动前景覆盖静止后景、无效前景与按需调度，OpenGL 验证分配失败恢复。

## 按视口递归累积稳定网格上的场景颜色

- 为观察多帧时域反馈，Renderer 可导出累积颜色、本帧深度、历史权重和样本数。每视口独立轮换目标；通过深度和邻域裁剪的历史按速度、亮度变化和样本数参与混合。
- 切镜或失效时从本帧重新累积。旧材质仅支持速度时仍可读取原始重投影。两个反馈附件一起成功后才发布。
- 默认与 Vulkan 配置 Release CTest 分别通过 2/2、4/4。双后端覆盖递归、视口隔离、运动降权及旧材质切换，OpenGL 覆盖附件分配失败与恢复。当前切片提供宿主读回。

## 按当前 3×3 邻域裁剪历史颜色

- 启用 `exportColorClippedHistory` 可读回经深度验证、YCoCg 裁剪后的前帧颜色。闭盒内原样保留 RGBA，盒外从当前颜色朝历史颜色取同一线段比例，保留前深度。裁剪失败时前序输出和显示仍可用。
- 默认 Release 2/2、Vulkan 配置 4/4。两端分别验证 Y、Co、Cg 最先限制线段的三个样例；只在右上对角有黑纹素、其余八个为 65504 的邻域，修复前暗历史 0.001 丢成 0，修复后两端均逐通道保留原值。OpenGL 注入裁剪目标分配失败并验证恢复。二进制宿主需重编。

## 按前帧表面深度拒绝遮挡历史

- `exportDepthValidatedHistory` 可同时取得原始和深度验证后的重投影。速度阶段对同一表面点插值前姿态裁剪坐标；支持此契约时在原 RGBA8 有效位附件的 GBA 中保存前深度的高 24 位。验证阶段以绝对加相对阈值拒绝上一帧的遮挡物。速度专用的旧材质仍可提供原始重投影。
- Release 默认 2/2、Vulkan 配置 4/4。双后端拒绝了深度 2.5 的旧遮挡，相机和物体前移时分别保留前深度约 3 和 2.75。0.035/0.045 的间隔实测覆盖阈值两侧，前深度 6 时 0.045 的间隔通过，OpenGL 格式定向故障和验证目标分配失败均保留原始输出。限当前透视相机与单采样刚体表面，近深度的另一表面仍可能通过。二进制宿主需重编。

## 导出速度重投影的场景历史

- 请求 `exportReprojectedHistory` 后，Renderer 取得同一视口的刚体速度、有效位和稳定历史，在当前稳定网格上导出前图颜色与最近深度。越界、背景及无效速度写零；连续性中断或目标失败可从帧结果判断。该诊断独立于最终 HDR 和历史写回；前后几何深度的一致性检查仍待实现。
- 两套 Release 通过默认 2/2、Vulkan 配置 4/4。移动表面前色/当前色为 8/2；前图第 64.375 列取到插值红值 5 和前图深度 3，当前深度为 2.5。分别注入最近邻取色和输出当前深度，均命中新断言。OpenGL 验证了重投影目标分配失败后的隔离与恢复。使用旧帧结构的二进制宿主需重编。

## 按视口推进零均值八帧投影抖动

- 两端 Viewer 可加 `--jitter-sequence` 观察 Halton(2,3) 八相的轮廓采样；宿主可开启 `useHaltonJitter`。偏移以渲染像素为单位，减去八项的实际均值，各视口只在成功发布 HDR 时推进；关闭后恢复手动物理像素偏移。稳定相机、拾取与运动矢量独立于光栅抖动。
- 默认 Release 2/2、Vulkan 配置 4/4。两端八帧位移和为 (0,5.96e-8)，两条测试边缘各覆盖一次，静止表面速度保持零；OpenGL 注入故障后从首相重新开始。带参数的 Vulkan Viewer smoke 成功呈现 7 帧，OpenGL Viewer 未单独目测。二进制宿主需重编。

## 按视口保存稳定网格上的 GPU 场景历史

- 启用 `captureSceneHistory` 后，可通过帧结果取得当前和此前成功捕获的 RGBA32F 纹理。固定网格上按当前抖动双线性采样镜头效果前的场景 RGB，最近深度换算为视空间正向距离写入 A，背景为零。每个视口两张目标合计每像素 32 字节，按需分配；关闭捕获、释放视口和更换尺寸会回收。
- Release 默认 2/2、Vulkan 配置 4/4。双端 97×61 的亮块两条边分别读到红值 6 和 3，平面深度为 3 和 3.00001。OpenGL 注入第二张目标分配失败后，当前帧仍有 HDR 与显示，后两帧重新建立历史。限非零世界键和实际单采样。二进制宿主需重编。

## 在帧结果中报告稳定相机历史的重置原因

- 宿主可通过 `viewHistoryStatus` 区分首次提交、身份变化、显式切镜、尺寸变化及此前未发布 HDR 等情况。只有连续帧携带前一稳定相机。成功换目标或本槽绘制失败时释放实例姿态，并保留下一成功帧所需的诊断。
- 默认 Release 2/2，Vulkan 配置 4/4。11 个状态均经渲染入口断言；OpenGL 注入 resolve 失败验证当帧、其他视口及随后两帧。多种重置条件同时成立时的优先级见架构文档，已实测零世界键与显式请求同时成立。使用旧帧结构的二进制宿主需重编。

## 按视口保存稳定相机与实例历史

- 同一 Renderer 可交替提交多个视口。各槽独立保存上次成功的稳定相机及有速度输出的 Scene 实例姿态；同槽更换世代会替换旧记录，关闭视口可按世代释放。成功调整尺寸清空所有历史；一个槽缺少 HDR 只中断本槽。旧残影仍在切换视口时从当前 HDR 重新累积。
- Release 默认 2/2、Vulkan 配置 4/4。交替视口的前相机矩阵分别匹配各自的上次提交；两端从 97×61 速度附件读回约一像素的独立纵向和横向位移。OpenGL resolve 故障验证了其他视口继续使用历史。多个视口目前共用同尺寸场景目标。

## 按需导出世界空间着色法线与材质粗糙度

- 单采样场景可通过 `exportNormalRoughness` 请求独立 RGBA8 附件。RG 存放八面体编码的世界法线，B 存放前向材质粗糙度，A 标识有效表面。着色器与前向绘制共用法线、双面翻转和遮罩判定；与速度分别调度，分配失败时仍可取得其他成功输出。
- Release 默认配置 2/2、Vulkan 配置 4/4。两后端正反面、旋转、法线与粗糙度贴图、遮罩的五组读回一致。两层材质重叠的法线仅有公共绘制路径的间接验证。当前只支持实际 1× 和显式配对的不透明、遮罩材质；使用原公共结构布局的宿主需重编。

## 按节点子树标记刚体运动不连续

- 新增节点瞬移标记，调用时的整棵子树递增运动世代。Scene 速度与显式快照分别检查实例世代，跨越瞬移时舍弃前姿态，其他节点保留其运动。多个快照可以独立判断同一标记；同一 Renderer 切换视口时仍中断自动历史。公开结构布局有变，宿主需重编。
- 默认 Release 2/2，Vulkan 配置 4/4。双端实测父、子、兄弟的有效位从 1/1/1 变为 0/0/1；子速度归零，兄弟独立移动 0.999809 像素。下一连续帧均恢复有效。

## 在 Scene 连续提交间匹配刚体前姿态

- Scene 入口在成功导出速度后保留实例键、世界矩阵和几何弱引用。下一次连续提交时自动匹配，新节点、同槽替换资源以及重新开启速度的首帧从无效开始。直接提交继续使用宿主指定的前次姿态。
- 默认 Release 2/2，Vulkan 配置 4/4。97×61 场景中两端实测移动 (0.999809,-0.999664) 像素，检查静止与历史失效的不同有效位，以及两种提交入口的隔离。

## 按需导出单采样刚体速度与有效性

- 直接提交带稳定键和前一姿态的实例时，可借用 RG16F 每帧 UV 位移和独立的有效性附件。按前向顶点位置与遮罩重画不透明队列，两帧分别做透视除法，剔除光栅抖动。无前姿态的前景仍遮挡后方。程序按实际材质变体和已编译源码配对，支持声明默认关闭。附件、绘制或结束失败保留诊断并使本次速度输出失效。
- 默认 Release 2/2，Vulkan 配置 4/4。双端实测一像素平移为 (0.999512,-1)，倾斜三角形的结果与深度反投影预期相差小于 0.001 像素。OpenGL 注入目标分配、管线、采样布局与结束转换故障，验证同帧 HDR／显示和下帧恢复。当前限定 1× 刚体和支持该变体的材质；二进制宿主需重编。

## 为连续成功帧提供前一稳定相机视图

- 同一世界、相机和视口连续发布 HDR 时，帧结果携带前一次稳定相机快照，可计算静止表面的相机运动。切镜、丢帧、视口切换或实际附件尺寸变化使历史失效。共享上下文的不同 Renderer 各自维护尺寸和历史，初始无尺寸时延后分配。二进制宿主需重编。
- 默认 Release 2/2，Vulkan 配置 4/4。双后端由实际深度重建的静止点在相机右下移动后产生约 (-1,+1) 像素的位移；GL 另测共享上下文、零尺寸起步及 resolve 失败恢复。

## 从场景深度与像素还原世界坐标

- 宿主可用已导出附件的像素与深度重建表面位置。按像素中心、实际宽高和本帧抖动换算坐标，复用稳定相机的反投影；背景与无效输入返回空值。
- 默认 Release 2/2，Vulkan 配置 4/4。两端在 97×61 目标实测零抖动及双轴抖动，重建点与射线平面交点的距离均小于 0.000012 个世界单位。

## 按需导出单采样场景深度

- 宿主可请求借用已写出的 D24S8 场景深度，按最近邻采样取得设备深度。默认关闭，实际多采样时只解析颜色，实际回退到单采样后可发布深度。公开帧结构变化，二进制宿主需重编。
- 默认 Release 测试 2/2，Vulkan 配置 4/4。GL/Vulkan 实际采样前景均为 0.966763，与投影期望一致，背景为 1；GL 另测 resolve 失败当帧与后续 1× 恢复。

## 在录制前定位渲染图必读输入缺口

- 增加只读输入预检，结合导入内容、子资源范围与生产者依赖给出缺少来源的 Pass、纹理及首个 mip／层。各输入分别判断可能性，实际分配、回调及多个输入能否同时就绪仍取决于执行。运行时的必读跳过日志包含具体原因。
- CPU 回归验证部分导入与依赖传播，双后端在零借用时检查乱序 resolve 图并实跑。默认 Release 2/2、Vulkan 配置 4/4。

## 按阶段使用区间借还瞬态渲染目标

- 基于输出执行时，整组 framebuffer 在首个访问前借用、末次访问后归还；所有导出候选保留到下次执行或清图。失败重入同样释放上一轮借用。全图执行可继续在执行后查看中间纹理。
- 双后端用两个物理 MRT 服务三个逻辑目标，核验重叠时分离、无重叠时复用、宿主读回及失败后恢复。64² HDR Bloom 返回时借用 65,536 B，峰值 81,920 B，含两个空闲显示目标的池总量 174,656 B。默认 Release 2/2、Vulkan 配置 4/4。

## 从导出与副作用根裁剪渲染图

- Renderer 反向保留可能影响最终 HDR、显示候选和跨帧历史的阶段。按子资源及写入版本判断可达性，运行时仍可在效果失败时回退。直接执行整图的入口继续运行全部回调。
- 默认 Release 2/2、Vulkan 配置 4/4。CPU 检查回退与只应保留的版本范围；双后端实际登记两个深度目标，仅导出的目标发生借池。首次借用省略与运行时跳过分别计数。

## 按版本依赖稳定调度乱序渲染阶段

- 图可预留 Pass 并在取得生产者句柄后补全声明。存在前向引用时，按 mip 和层保护版本读者与原地更新，汇总依赖后安排独立写入链的物理覆盖顺序；就绪项优先执行登记较早者。冲突与环在录制前报告。
- CPU 回归覆盖独立 mip、顺序覆盖、同版竞争、普通加载与只读后丢弃、多资源假环和真实环。双后端以乱序声明执行 MSAA resolve 和附件加载，分别读回两个颜色槽。默认 Release 2/2、Vulkan 配置 4/4。大型图编译成本尚未测量。

## 按写入生产者读取纹理子资源

- 渲染图按 mip 和层记录最近一次保留写入的 Pass。读取可指定生产者，建图校验写入范围，执行时按实际结果准备纹理。MSAA resolve 指定场景 Pass 产生的自发光遮罩，HDR 延续灯光标记写后的颜色。
- CPU 回归区分局部成功、跳过和失败，拒绝未覆盖整张纹理或来自旧帧的生产者。默认 Release 2/2、Vulkan 配置 4/4，双后端 MSAA、Bloom 与显示像素通过。

## 分离瞬态 framebuffer 与附件纹理句柄

- 图按帧发放 framebuffer 句柄。Bloom、瞬态镜头、Tone Mapping 与 FXAA 回调据此借用目标，各自用颜色纹理句柄声明访问和输出。保留原按附件查询目标的接口。
- 默认 Release 2/2、Vulkan 配置 4/4。双方用同一夹具清除 13×7 MRT 和仅深度目标，核验两个颜色槽的 HDR 读回、同槽复用时旧句柄失效，以及正常显示和分配失败回退。

## 从瞬态附件描述继承加载依赖

- 图在登记 Pass 时按实际槽位解析 Load，要求本次执行中已有内容；读写声明与附件保存动作一并校验。防止复用池中旧目标时把残留像素发布为新输出。
- 回归在旧实现上复现了错误。OpenGL 与 Vulkan 都验证了未初始化的颜色或深度令 Pass 跳过，以及同帧 resolve 后 Load 原样保留两个颜色槽。默认 Release 测试 2/2、Vulkan 配置 4/4。

## 在渲染图显式导出 HDR 与显示帧

- Renderer 在建图时登记两组有序候选。图完成执行后分别发布优先级最高且本次成功写出的整张纹理；未写出时可回退，清图后旧导出句柄失效。返回给宿主的两张纹理沿用原借用期限。
- CPU 回归覆盖重复执行、失败与跳过、无效候选以及清图后的槽位复用。Release 默认测试 2/2、Vulkan 配置 4/4，双后端 HDR 和显示像素对照通过。

## 按颜色槽与深度模板附件保存或丢弃渲染结果

- 附件默认保留；选择丢弃后，图使对应 mip 和层失效，其余附件仍可读。瞬态附件的简写访问继承 framebuffer 描述，显式冲突在分配前报错。池重用时刷新动作。
- Vulkan 分别设置保存动作；OpenGL 4.3 的区间失效调用只覆盖本次渲染区域和选定槽。旧 OpenGL 上同样遵守图的可读性约定。
- Release 默认测试 2/2、Vulkan 配置 4/4。双后端验证丢弃后的消费者跳过、相邻颜色保留及复用后写回；单独的 OpenGL 4.3 回放核对了实际调用参数。

## 统一自研代码的中文注释与可读性要求

- 将引擎、编辑器、示例、测试、构建脚本及配套着色器中的英文说明改为中文，保留资源所有权、渲染坐标和回归测试预期值的推导。AGENTS.md 将中文注释与可读性纳入实现和复审。
- 主仓与资源子模块的差异格式检查通过，8 个改动的着色器通过 GLSL 校验。Release 下的 material_pipeline 及 OpenGL/Vulkan 双后端 backend_render_parity 均通过。

## 根据实际 framebuffer 附件声明加载依赖

- 阴影、场景和灯光标记使用附件描述中的 mip、层与加载动作。加载可写附件要求旧内容，清屏产生写入，只测试已加载深度时保留其写出状态。显式 Load 与旧 None 同值。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。CPU 用例验证读写和子资源边界；两后端既有图像回归覆盖阴影、场景及调试标记。

## RenderGraph 支持按 mip 和图层声明初始内容

- 外部纹理可声明一个或多个已初始化的子资源范围。别名使用相同句柄并合并范围；每次执行从初始声明开始。旧整纹理布尔入口继续可用，Motion 以显式入口导入历史。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。CPU 测试覆盖两个不相邻的 cubemap 子资源、交叉范围、越界、整图采样和补充声明；双后端验证既有 Motion 读回。

## 同图重新导入临时附件时复用原句柄

- 用池内纹理对象重新调用 importTexture 时复用当前图的纹理记录。仅外部纹理可补充初始内容声明，重复导入临时附件继续遵守本次执行的写入与重叠检查。
- 旧实现因创建第二个身份而触发新断言。Release CTest 默认 2/2、启用 Vulkan 的配置 4/4，双后端验证颜色与深度别名、必读回退和同 Pass 重叠拒绝。

## 临时 framebuffer 的各个附件具有独立图句柄

- RenderGraph 根据 framebuffer 描述登记各颜色槽和可选深度附件，每张纹理独立跟踪用途与内容，整组只从池借用一次。支持仅深度目标。旧的临时目标入口继续返回颜色槽 0。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。双后端清屏并读回两个 MRT 颜色槽，执行仅深度清屏，并验证单槽失败、重复执行、按组归还及旧句柄失效。

## 后处理直接消费场景交付的自发光遮罩

- MeshRenderer 返回具名 HDR 与自发光遮罩图句柄，多采样时交付一同 resolve 的两个目的附件。后处理复用这些句柄声明输入，移除对场景 framebuffer 附件次序的依赖。Renderer 按实际场景目标大小生成投影和显示输出。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。沿用双后端 MSAA、材质遮罩、场景高亮与矩形 Bloom 读回，以及 OpenGL 遮罩转换和 resolve 故障回退断言。

## 栅格投影支持独立于稳定视图的像素抖动

- 宿主在帧选项中指定渲染像素偏移。Renderer 按实际附件各轴尺寸平移场景投影，将生效偏移和稳定拾取视图一同返回。默认零，单轴最多半个像素。使用旧公共布局的宿主需重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。97×61 双后端边缘 HDR 与稳定射线均有验证；刻意用高度换算 X 时，临界探针由 (0,8) 变为 (8,8)，回归测试失败。

## Transform 编辑按层级使世界矩阵失效

- Scene 遍历树时只重算局部写入、挂载、换父及其后代的世界矩阵。Transform 保留 T·S·Rz·Ry·Rx·Source 顺序，导入、Viewer 与 Editor 均通过 setter 写入。直接访问旧字段的宿主需迁移到访问器并重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4，干净独立 Debug CPU 测试 1/1。覆盖隐藏后代、重挂、赋值和实际重算数。OpenGL Viewer 回放验证平移 Gizmo 及 Inspector X 编辑均在下一帧改变世界矩阵。

## 场景按 ID 索引已挂载的节点

- Scene 为根和全部已挂载后代维护借用索引，按 ID 查找和归属检查使用哈希表。子树所有权仍在树中，挂载分配异常时撤回登记，摘除时移除该子树，改父保留身份。Scene 布局变化，外部二进制宿主需重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。覆盖根、零 ID、挂载拒绝、改父、摘除、跨场景重新挂载及销毁。分配异常经代码核对，未注入。

## 场景提取可按前次模拟快照关联实例姿态

- 双参数提取重载按世界和实例键复制前次世界矩阵。宿主决定模拟快照何时推进，多个视口可以共享同一对姿态。新出现、键缺失或歧义的实例保留空值。单参数提取继续只提供当前姿态，使用旧实例布局的宿主需重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。改父换序后当前与前次平移分别为 5 和 2，重复提取、换世界、子网格新增和删除重建均有断言。

## 场景提取提供稳定的子网格实例键

- 同一几何可以属于多个节点和子网格。提取输入保存节点 ID 与节点内只追加的 Mesh 槽号，宿主可为直接提交指定自己的键。旧用法可留空，使用旧 RenderInstance 二进制布局的宿主需重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。material_pipeline 验证共享资源、前序槽恢复、改父改变遍历顺序以及销毁重建时的键。

## 同一相机切换视口时隔离运动模糊历史

- 宿主可在每次提交时指定视口槽位与世代。切换槽位或重用槽位时，Renderer 清除上一次提交的累积结果。默认值保留单视口调用方式。公共类型布局变化，外部二进制宿主需重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。两后端在同一相机换视口、继续当前视口及重用槽位时，HDR 红值依次为 4、3.8、0。当前 Renderer 保留一套运动历史。

## 原址重建相机时重置运动模糊历史

- Camera 为每次构造分配进程内身份，赋值保留目标身份。Renderer 从 CameraView 读取该身份，避免将同地址的前一台相机误认为当前相机。使用旧公共类型布局的宿主需重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。相同相机连续帧的 HDR 红值为 0.1，原址重建后两个后端均为 2。旧实现读到 0.29。

## 场景提取结果延长灯光生命周期

- 提取帧保存 Scene 灯光集合的共享所有权。原输入或 Scene 释放后，副本仍能提交提取时的主方向光与点光。灯光对象的身份和属性编辑保持可见。手工提交外部灯光的宿主继续负责其生命周期，使用旧 Scene 或帧输入布局的二进制宿主须重编。
- Release CTest 默认 2/2、启用 Vulkan 的配置 4/4。双后端在销毁 Scene 后从副本渲染并核对原 HDR，释放最后一个输入后灯光集合随之释放。

## 独立提取 Scene 的渲染输入

- `extractRenderFrameInput(Scene&)` 更新世界变换并收集可见实例。Scene 的渲染入口复用该函数。宿主也可在现有灯光借用期内显式提交提取结果。两条入口保留原来的历史身份判定。
- 两套 Release CTest 通过 2/2、4/4。OpenGL 和 Vulkan 均验证父节点移动、层级隐藏、共享网格以及旧提取结果的中心 HDR 读回。

## Ripple 支持由应用时钟驱动的像素波纹

- 工作台可调波源、振幅、波长、传播速度、衰减半径并重新触发。应用通过帧选项指定同一参数与起始秒数，默认继续使用旧 UV 波纹。像素模式按输入纹理宽、高换算坐标，按经过时间计算波前和周期。使用旧帧布局的二进制宿主须重编。
- Release CTest 默认 2/2、干净 Vulkan 配置 4/4。97×61 场景的等距横纵探针均从暗色 0.03 取到亮色 8，半纹素位置两端均读出 4.015。移除衰减的 shader 副本触发对应断言。OpenGL 工作台回放验证开关和重新触发。

## Bloom 可从场景 HDR 提取高亮

- 工作台可在材质自发光遮罩和场景高亮间切换。新预滤在半尺寸第一层按源纹素位置提取线性 Rec.709 亮度，曝光前阈值和软膝决定贡献，四点等权平均后使用现有重建链。原有调用默认使用材质遮罩。跨二进制边界传递帧选项的宿主须重编。
- Motion 按实际 Bloom 输入、强度和高亮参数复用历史。默认 Release CTest 通过 2/2，干净 Vulkan 配置通过 4/4。两端验证单亮纹素、色相保持、曝光独立、软膝和历史切换，累积与重置后的 HDR 红值分别为 2.2 和 2。OpenGL 故障注入验证缺预滤 shader 时的场景回退与恢复，工作台鼠标回放通过来源往返切换。

## 小视口 Bloom 在首次达到 1×1 时结束降采样

- 按视口较长轴确定层数，五层封顶。窄长附件沿剩余长轴继续降采样。只有一层时直接将该层与场景合成，省去重复的 1×1 目标与绘制。
- 默认 Release CTest 通过 2/2，启用 Vulkan 的配置通过 4/4。两个后端在 1×1、2×2、5×3、17×1、1×17 逐一验证层数以及恒定非零发光场的线性 HDR 增益。旧实现能触发新增计数断言。

## 首层 Bloom 直接降采样场景遮罩

- 删除全尺寸 RGBA32F 遮罩副本及复制 pass。五级降采样直接从场景单采样遮罩开始，保留各级采样位置、升采样和线性 HDR 合成。旧 highlight shader 仍可按名称查询。
- 两套 Release CTest 通过 2/2 和 4/4。RTX 3080 双后端的 18 条 HDR 探针记录与原实现在输出精度内一致。1280×720、1×/2×/4× 开启 Bloom 时池峰值均减少 14,745,600 B。OpenGL 拒绝遮罩、最小 mip 或重建结果的采样时均返回场景 HDR，解除故障后恢复 Bloom。

## 记录旧 Bloom 在各 MSAA 档位的成本

- `--measure-bloom` 在相同 1280×720 场景分别请求 1×、2×、4×，每档对照关闭与开启 Bloom 的 HDR 输出、整帧 GPU 时间和池峰值。按实际场景采样数报告单采样遮罩与额外 MSAA 附件估算，两项已计入场景附件总量。
- Release CTest 默认配置通过 2/2，Vulkan 配置通过 4/4。RTX 3080 两后端各六档均获得 120/120 个样本。常驻遮罩为 14,745,600 B，开启旧 Bloom 后瞬态池峰值增加 39,297,280 B。各请求均取得原档。

## 比较径向滤波档位的全帧 GPU 时间

- 双后端基准加入 `--measure-radial`，在同一 1280×720 离屏场景比较关闭、旧十点及像素 4/10/16 点五档。沿用 AA 的 GPU 查询与分位数计算，每档预热 30 帧并测量 120 帧，逐帧核对预期 HDR 和色调映射输出。
- 两套 Release CTest 通过 2/2 和 4/4。RTX 3080 两轮径向测量均取得十个完整窗口；AA 短测与长测分别得到八个完整窗口。Vulkan 像素十点档两轮全帧 P95 为 3.801 和 0.326 ms。运行间波动较大，默认核沿用旧十点。

## 验证径向滤波的保护边界和零采样长度

- 在 64×64 场景中固定同一个暗探针，验证内外半径相等时，恰在边界的像素保留原色，边界外一像素取得完整十点采样响应。97×61 用例在四角已有拖影的条件下，仅将最大长度调至零，检查七个线性 HDR 探针的 RGBA 与原图逐项相等。
- 默认 Release CTest 通过 2/2，启用 Vulkan 的配置通过 4/4。OpenGL 和 Vulkan 的边界红值均为 0，外侧均为 1.44023。独立 shader 副本将边界改为排除等号，或将零长度解释为无限长度时，OpenGL 分别触发对应的新断言。

## 在径向模糊中按像素控制范围、长度和采样数

- 显式开启 Pixel filter 后，两个后端按实际输入纹理尺寸计算采样距离，工作台可调保护半径、渐变结束半径、最大长度、原色权重和 4/10/16 点采样档。默认继续使用原十点核。像素模式保留输入 alpha，旧核保留既有的 alpha 1 语义。使用旧帧选项布局的二进制宿主需重编。
- 默认 Release CTest 通过 2/2，干净 Vulkan 配置通过 4/4。RTX 3080 双后端在 97×61 夹具上的横纵响应一致，四角贡献与参考值相符。缺 shader 时可回退到 Bloom 或场景 HDR。OpenGL 工作台已验证像素上限、档位与原色权重。当前三档均为全分辨率，尚无 GPU 成本对照。

## 统一解析旧后处理预设并显示 HDR 阶段

- Renderer 和 Editor 共用旧预设解析，保留隐式 Bloom、显式开关和零强度语义。工作台显示下一帧选择的 HDR 阶段。重复点击已选 Origin 保留宿主传入的旧 Bloom 预设。
- Release 默认 CTest 通过 2/2，Vulkan 配置通过 4/4。CPU 覆盖 18 种组合，双后端保留旧径向 HDR 探针值。OpenGL 旧宿主回放验证连续点击 Origin 后 Bloom 仍生效，再切换到 Radial 时两阶段均被选中。

## 在工作台调节径向模糊中心与强度

- 帧选项向两个后端提供径向采样中心和长度比例。OpenGL 工作台可在固定镜头下编辑这两个参数并单独切换 Bloom。旧调用沿用中心 (0.5, 0.5)、强度 0.3 和原采样权重。使用旧帧选项布局的二进制宿主需重编。
- Release 默认 CTest 通过 2/2，Vulkan 配置通过 4/4。两后端验证零强度、偏心采样、参数越界与非有限值处理。在 64×64 夹具上，默认 Bloom 与 Radial 的线性 HDR 红通道保留旧版 (8,24) 探针值 2.41155，容差为 0.003。OpenGL Viewer 已实操核验拖影方向及 Bloom 开关。

## 在双后端基准报告场景附件的采样能力

- 常规 parity 与 AA 基准按场景实际用途分别查询 HDR 颜色格式与深度模板格式，在 1×、2×、4× 三档分别打印结果，便于定位限制 MSAA 的附件。实际生效档位仍由渲染结果核对。
- Release 默认 CTest 通过 2/2，Vulkan 配置通过 4/4。RTX 3080 上两后端三档均支持两种附件，短测八档各取得 15/15 个样本。尚未在两种格式支持档位不同的设备上实测。

## 在 AA 测量行中记录构建配置

- 为便于复现和比较耗时，双后端基准从编译目标取得 CMake 配置名，每条短测或长测记录均输出 `buildConfig`。配置名为空时输出 `unspecified`。
- 默认和 Vulkan 配置的 Release CTest 分别通过 2/2 和 4/4。OpenGL 与 Vulkan 各四档的 Release 长测、RelWithDebInfo 短测均记录了对应配置名，样本数分别为 120/120 与 15/15。空配置名和无计时设备仅经代码核对。

## 报告设备的计算工作组上限

- 为判断计算工作负载的尺寸约束，设备快照和 AA 基准分别报告每次 dispatch 的各轴工作组数上限、每组各轴的局部尺寸上限，以及每组的总调用数上限。OpenGL 从具备核心或扩展支持的当前上下文读取，Vulkan 从所选物理设备读取。
- 两套 Release 构建通过，默认 CTest 通过 2/2，Vulkan 配置通过 4/4。RTX 3080 上双后端各四档短测均取得 15/15 个样本，工作组上限分别与 OpenGL 原生查询和 `vulkaninfo` 一致。OpenGL 4.3+ 核心路径和无计算扩展路径尚未实测。使用旧设备快照布局的二进制宿主需重编。

## 显示场景 MSAA 的实际档位与降级原因

- MeshRenderer 在附件协商与 resolve 回退时记录原请求档位的失败原因，由有效帧发布给两个 Viewer 与 AA 基准。相同目标被复用时保留适用的原因，重新协商后更新。
- Release 默认 CTest 通过 2/2，启用 Vulkan 后通过 4/4。OpenGL 故障注入覆盖无效请求、不支持的深度采样数、目标创建失败和 resolve 失败后的恢复。RTX 3080 双后端短测八档各 15/15，Vulkan 正常窗口的 4× 标题已核验。OpenGL 面板尚未人工目测，旧二进制宿主需重编。

## 报告设备二维纹理尺寸和同时颜色输出上限

- AA 基准的设备行新增最大二维纹理边长和同时颜色输出数，便于核对场景对设备的要求。两个后端均从实际设备读取，以颜色附件和片元输出两项上限的较小值报告同时颜色输出数。具体格式、用途和样本数仍由资源创建路径校验。
- 默认与 Vulkan 配置的 Release 构建通过，CTest 分别通过 2/2 和 4/4。RTX 3080 的双后端短测八档均为 15/15，报告值为 32768 纹素和 8 个颜色输出。尚未在两项颜色上限不同的设备上验证；公共快照的二进制使用方需重编。

## 记录双后端 AA 基准实际使用的设备与驱动

- 为方便复现测量，基准在计时前通过 `RenderContext::deviceInfo()` 记录设备名、API 主次版本及驱动描述。OpenGL 查询当前上下文，Vulkan 查询创建逻辑设备时选定的物理设备。
- 默认和 Vulkan 配置的 Release 构建通过，CTest 分别通过 2/2 和 4/4。RTX 3080 上的长测八档均收齐 120 帧，日志记录 OpenGL 4.2、Vulkan 设备支持 1.4、驱动 591.86。异构多卡未实测，使用旧 RHI 二进制接口的宿主需重编。

## 增加双后端 AA 基准的长采样窗口

- 为观察离屏 GPU 耗时的波动，在原 5 帧预热、15 帧测量的短测旁新增 `--measure-aa-stable`，每档预热 30 帧、测量 120 帧。完整窗口报告中位数、最近秩 P50/P95、实际场景采样数和 FXAA 状态，以及池内附件借用峰值。
- Release 默认配置 CTest 通过 2/2，启用 Vulkan 的配置通过 4/4。RTX 3080 上单独运行两种基准，OpenGL 和 Vulkan 各四档均收齐样本。未在缺少 GPU 计时器的设备上实测。

## 在工作台显示瞬态目标池借用量与峰值

- 为了区分帧内同时借用的附件与已经归还的缓存，RenderTargetPool 统计当前借用字节数和清池以来的借用峰值。RenderGraph 面板以 MiB 展示这两项和池内已分配总量。
- Release 默认配置 CTest 通过 2/2，启用 Vulkan 的配置通过 4/4。OpenGL 回归覆盖闲置缓存、分配失败后恢复、归还和清池。数字仅估算池内附件，面板尚未人工目测。

## 增加非方形视口的 Bloom 回归测试

- 双后端测试复用 Viewer 的自发光样例，在 97×61 视口检查平场和四个位置的线性 HDR 贡献，覆盖光晕在横向与纵向的采样。
- 切片验证记录中，默认 Release 配置的 CTest 通过 2/2，启用 Vulkan 的配置通过 4/4，包括 OpenGL 与 Vulkan 的离屏读回。

## 为 Viewer 添加自发光点光源灯体

- Viewer 为点光源创建共享立方体几何的灯体，材质自发光进入场景 HDR 与 Bloom 遮罩。OpenGL Viewer 在渲染前同步灯体的位置。两个 Viewer 共用三盏位于地板外围的发光灯，为场景中央的导入模型留出空间。
- 默认前向光照容量从 4 盏扩展到 8 盏。渲染器的提交上限和资源子模块的着色器数组同步。
- Release 构建和 CTest 通过，OpenGL 2/2，Vulkan 4/4。双后端读回验证第八盏灯参与光照，Viewer 冒烟覆盖灯体创建、glTF 导入和呈现。使用 OpenGL 离屏渲染检查默认曝光下的亮核与有色光晕。

## 校验渲染图访问并完善 HDR 后处理

- RenderGraph 按声明顺序执行，录制前校验纹理用途、句柄和子资源范围。Pass 以成功、跳过或失败发布输出。可选采样转换失败时仍可消费已准备好的输入，同帧结果和外部初始化纹理采用各自的可用规则。
- Bloom 开关与强度独立于其他效果。关闭、不可用或强度为零时，后处理直接使用场景 HDR。屏幕纹理使用边缘钳制，避免卷积从屏幕对侧采样。旧调用方省略开关时继续沿用原有预设。
- Radial 和 Motion 混合线性 HDR，并交给共享显示阶段进行一次 Tone Mapping。禁用 Bloom 或回退时不复用含有不同 Bloom 强度的历史。
- Release 构建和 CTest 通过，OpenGL 2/2，Vulkan 4/4。覆盖图校验、可选输入回退、屏幕边缘、Bloom 增益、模糊 HDR 读回和 Vulkan Viewer 冒烟。Shader 随资源子模块更新。

## 按整次右键手势处理 Viewer 相机输入

- Viewer 在右键手势开始时决定相机与 ImGui 的输入归属。进入 GLFW 捕获后立即采样虚拟光标作为基准，释放时结算末段位移，失焦时取消捕获。
- Release 材质回归覆盖按住右键跨越 UI、快速短拖、释放末段与失焦恢复。OpenGL Viewer 冒烟运行至呈现阶段，桌面鼠标手势未人工复测。

## 明确场景对象与渲染宿主的所有权

- 场景树和灯光原先由裸指针持有，挂接依赖调用方手工交出所有权。Scene 和 SceneNode 现在用 `unique_ptr` 独占根节点、子节点、Mesh 实例及灯光。挂接成功时转移所有权，摘除时将所有权交回调用方。SceneNode 声明为 `final`，派生节点无法绕过挂接的所有权契约。
- Editor 按场景 ID、节点 ID 和 Mesh 下标保存选中状态，每帧从当前场景解析。RenderGraph 从构造开始独占 Pass。OpenGL Viewer 在窗口上下文销毁前释放 GPU 资源和 ImGui 后端，并在 Renderer 析构前解除窗口回调的数据关联。
- OpenGL 和 Vulkan 的 Release 构建通过，CTest 分别通过 1/1 和 3/3，覆盖挂接拒绝、换父节点、跨场景重新挂接、销毁后查询和双后端渲染。编译探针确认派生节点被拒绝，具体 SceneNode 的挂接调用仍可编译。Editor 鼠标交互未人工复测。

## 让 Visual Studio 构建入口兼容现有目录

- 新目录默认使用 VS2022 x64，已有 CMake 缓存时沿用原生成器。脚本接受显式生成器和构建目录，并将 CMake 的退出状态传回调用方。
- 验证了既有 VS2019 缓存的重配置。显式指定 VS2019 后，含空格的新目录通过干净配置、Release 构建和 OpenGL CTest（1/1）。对既有目录指定冲突生成器时，CMake 返回失败，缓存保持原样。本机未安装 VS2022，已确认新目录默认选择该生成器。

## 将引擎构建基线升级到 C++17

- 构建声明同步到引擎代码使用的语言特性。CMake 通过 `engine` 的公开编译特性传递 C++17 要求，后端、Editor、Viewer 和测试沿用此要求，第三方目标保留其各自的构建设置。最低 CMake 版本调整为支持该特性的 3.8。
- README 区分项目配置下限、构建与测试命令，以及 VS2022 生成器和 Vulkan SDK 版本检查的 CMake 要求。
- VS2019 x64 生成的引擎、后端、Viewer、Editor 和测试工程使用 `stdcpp17`。OpenGL 和 Vulkan Release 构建及回归均通过。关闭 Viewer 和测试后，独立 Engine 也通过全新目录的 Release 配置和构建。

## 创建缺失的日志父目录

- Logger 会创建日志路径中缺失的父目录。干净检出首次运行 CTest 时，材质回归可以直接写入 `logs/material-regression` 中的临时模型。

## 支持双后端场景 MSAA

- 默认保持 1×。OpenGL 和 Vulkan 按场景颜色、Bloom mask 和深度模板格式协商 2×、4×，无法分配时下降档位。Renderer 在灯光调试绘制后 resolve 两张颜色附件，后处理和宿主继续消费单采样输出。Viewer 可请求档位并显示实际值。
- 多采样场景写入后若 resolve 或其资源转换失败，本帧不发布颜色，下一帧起回退到 1×，修改采样档位或成功调整尺寸后可重试。OpenGL RHI 在顶层 Pass 开始时单独报告遗留 GL 错误，让 Scene Pass 的发布检查只反映本次绘制。
- 颜色 resolve 限定为线性格式，公共校验拒绝成组写入中的重复目标。公开接口明确附件准备、访问状态转换与录制时序。两套后端统一查询与创建规则，Vulkan 结合帧内错误检查决定是否发布整组结果。回归直接验证两张颜色附件独立写入、复用目标时拒绝录制、无效用途和 sRGB 描述被拒绝，以及注入帧内诊断时 Vulkan 返回失败。
- Release OpenGL CTest 1/1、Vulkan CTest 3/3 通过。覆盖斜边、Alpha Mask、透明混合、Bloom、FXAA 组合、灯光标记遮挡、resize、分配回退和 resolve 失败。OpenGL Viewer 用 `--msaa=4 --fxaa` 启动并核对日志。Vulkan 同步验证覆盖帧间档位和尺寸切换。
- 故障注入验证了 resolve 持续失败时仍能连续输出新的 1× 帧、转换失败时跳过 resolve，以及宿主遗留 GL 错误与本次场景绘制错误的独立归因。
- OpenGL 多采样 Pass 隔离宿主的采样覆盖开关和逐采样着色，结束后恢复状态。共享上下文回归以全零 sample mask、coverage 和全比例 sample shading 验证场景像素仍与正常 4× 帧一致，并核对 Pass 内实际状态和恢复后的宿主参数。
- RTX 3080 的 1280×720 斜边与细杆场景中，按 1×、FXAA、2×、4× 顺序，OpenGL 的 GPU 时间中位数约为 0.039、0.067、0.110、0.130 ms，Vulkan 约为 0.032、0.057、0.094、0.103 ms。场景及显示附件合计估算为 38.7、45.7、102.0、165.2 MiB。使用 5 帧预热和 15 帧测量，范围从场景绘制到显示输出。结果限于该 GPU、分辨率和测试场景。

## 修复 Viewer 呈现失败恢复与 sRGB 编码

- Vulkan Viewer 在显示结果或呈现绘制不可用时，将已获取的交换链图像清屏并提交，后续帧继续尝试。普通窗口目标通过 Shader 执行标准分段 sRGB 编码，sRGB Vulkan 目标交给硬件编码。
- Vulkan Viewer 每个已获取帧同步交换链尺寸，Renderer 只在目标无效或尺寸变化时调整附件。故障注入覆盖首次分配未完成时的同尺寸恢复与有效同尺寸请求的快速返回。Vulkan Viewer 冒烟覆盖之后的尺寸切换。
- 双后端测试读取手动与硬件编码的 8 位目标，校验七个已知灰阶。Vulkan Viewer 冒烟覆盖两次清屏和后续帧恢复，并检查 Vulkan 验证错误。
- Vulkan RHI 将帧内错误检查与 Context 的累计验证诊断分离。回归通过调试回调注入一次验证错误，核对失败帧的输出被拒绝、下一帧恢复 HDR 与显示颜色，以及累计诊断仍保留。

## 添加显示阶段 FXAA

- FXAA 独立于 HDR 后处理选项，使用映射后的感知亮度寻找边缘，并从线性颜色纹理采样。Shader 或临时目标不可用时，返回同帧 Tone Mapping 颜色。两个 Viewer 支持启动参数，OpenGL Editor 可以在运行时切换。
- Release 回归覆盖斜边、细杆、纯色、切换、Bloom 组合、resize、Shader 恢复及目标分配失败。OpenGL CTest 通过 1/1，Vulkan 配置通过 3/3，包含显示像素对照和 Viewer 冒烟。

## 将 Tone Mapping 收敛为引擎共享显示阶段

- 在 RenderGraph 建图时登记 HDR 候选，供 `RenderedFrame::color` 和显示 Pass 共用。通过可选的 `displayColor` 返回映射后的线性颜色，窗口呈现负责显示编码。Vulkan 读回覆盖显示目标的 RGBA16F 格式。
- 在加入 FXAA 前独立验证了 Release OpenGL CTest 1/1 和 Vulkan CTest 3/3。曝光数值、HDR 保留、后处理回退、resize 和两个 Viewer 的显示路径均有回归或运行日志。

## 精简 Visual Studio 构建目标与 Viewer 部署

- 首次打开启用 Viewer 的解决方案时，默认启动项为 `example`。构建目标按 Engine、Viewer、Third Party、Tests 和 Build Tools 分组。顶层通过 `BUILD_TESTING` 注册回归。方案包含 `RUN_TESTS`，去掉了四个 CTest 仪表盘项目。
- Assimp 和可选的 Vulkan 运行库由 `example` 内的一条复制规则部署到实际输出目录。默认构建和单独构建 Viewer 都能在无需重新链接时补齐缺失的 DLL，解决方案中少了独立的复制项目。
- 核对默认配置、关闭测试的 Viewer 配置和纯 Engine 配置生成的解决方案。Release 构建与 OpenGL CTest（1/1）通过。默认构建和单独构建 `example` 均通过 Assimp DLL 补齐验证，后者覆盖了含空格的自定义输出目录。
- 启用 Vulkan 的 Release 配置通过 CTest（3/3），覆盖双后端像素对照与 Vulkan Viewer 冒烟。单独构建 `example` 补回全部三个运行时 DLL，Viewer 无需重新链接。

## 新增独立于 Scene 的渲染提交入口

- 自行管理世界的宿主可直接提交 `RenderFrameInput`，提供网格、材质、世界矩阵、局部 Bounds、灯光和可选 HDR 环境。Viewer 的 Scene 入口适配为同一输入，共用队列、渲染 Pass 和帧输出。
- 宿主可用非零 `historyKey` 关联连续帧。切换到不同输入来源、世界或相机时清理旧历史。零键每帧重新建立历史。
- Release 下 OpenGL CTest 通过 1/1，Vulkan 配置通过 3/3。以 `BUILD_VIEWER=OFF` 单独构建并运行 `backend_render_parity`，宿主直接提交 packed glTF 网格，验证两后端 HDR 像素、视锥裁剪和阴影候选，Vulkan 验证层未报错。

## 分离模型导入、资源准备与场景实例化

- `Engine/Assets` 包含 Assimp 导入器、AssetManager、材质、共享几何和 ShaderLibrary。导入器用文件与压缩内嵌纹理请求回调访问资源，AssetManager 保存缓存并在全部网格上传后发布。Scene 从已准备的模型资产实例化节点树。
- MeshResource 只持有 Geometry 与统计所需计数。Forward 与 Shadow Pass 使用本帧的 RenderContext 提交索引绘制。
- Release 材质回归覆盖导入层级、贴图语义、同路径失败重试和共享几何。双后端对照与 Vulkan Viewer 冒烟通过。

## 移除闲置的旧数学库和引用计数指针

- 仓库与本机同级项目的源码检索未发现旧数学类型和 `TRefCountPtr` 的外部消费者，移除这组头文件与实现。活动路径继续使用 GLM、Bounds 与渲染视锥。
- Release 构建、OpenGL CTest 和 Git 差异检查通过。其他机器上的宿主依赖未纳入检索。

## 移除闲置的内嵌 Shader

- 移除无引用的 `ShaderCode`，运行时 Shader 继续由 ShaderLibrary 从资源目录加载。
- Release 构建、OpenGL CTest 和 Git 差异检查通过。

## 将飞行相机控制移入 Viewer

- Camera 保存姿态和投影，Example 的 FlyCameraController 处理移动、鼠标、缩放及俯仰约束。Viewer 继续管理键鼠输入和 ImGui 的互斥，Editor 沿用实际显示帧的 CameraView。
- Release 回归覆盖移动、俯仰、缩放边界和拾取射线。OpenGL Viewer 冒烟到达屏幕 Pass。键鼠交互与 Gizmo 拖拽未手工复验。

## 统一场景树的层级可见性

- 父节点隐藏时，后代网格从绘制、阴影候选和拾取中移除。重新显示父节点时继续遵循各子节点自身的开关。Editor 保留隐藏节点的树项及 Inspector 开关，并隐藏对应的视口选框与 Gizmo。
- GPU 回归覆盖隐藏、重新显示和换父节点时的绘制、阴影候选及拾取。Release OpenGL 回归、双后端对照与 Vulkan Viewer 冒烟通过。

## 将 GameObject 收敛为 SceneNode

- 场景节点迁入 `Engine/Scene` 并直接持有 Transform。移除旧 Renderable、空组件容器、闲置对象 ID 和仅写入的 Transform 脏标记。Scene 继续管理挂载、换父节点、摘除和世界矩阵递归。
- 保留导入节点矩阵和共享几何。Release OpenGL 回归覆盖实例变换、挂载与摘除，双后端对照与 Vulkan Viewer 冒烟通过。

## 统一 RHI 绘制路径并接入 Vulkan

- 几何和全屏绘制原先依赖 VAO 与 Buffer 编号。RHI 现在以 Geometry、字节布局、索引类型和绘制范围表达提交，AssetManager 与 MeshResource 继续缓存共享几何。
- Pass 的附件身份包含纹理、mip 和层。RHI 处理绘制范围、清除与保留、深度偏移和原生状态。IBL 的立方体面、预滤波 mip 及 BRDF LUT 复用相同的附件接口。AssetManager 负责 HDR 解码，调试 Shader 只输出场景颜色。
- 默认光照、阴影、调试、Bloom 与其他后处理共用同一个 Renderer。Bloom 每级分别登记读写用途，RenderGraph 按纹理子资源建立依赖。Vulkan 执行布局转换，并在帧完成后回收在飞资源。
- OpenGL 与 Vulkan 分别由 `engine_opengl` 和 `engine_vulkan` 提供。Vulkan 用 shaderc 和 SPIRV-Cross 将命名 GLSL 参数映射到 Vulkan 绑定。Viewer 支持 `--backend=vulkan`，ImGui 编辑面板仍由 OpenGL Viewer 驱动。
- Vulkan 后端依赖 LunarG Vulkan SDK。验证版本为 1.4.363.1，运行设备需支持 Vulkan 1.3。shaderc 与 SPIRV-Cross 使用 Apache-2.0 许可，由 SDK 提供，CMake 在 Windows 复制两个运行时 DLL。Vulkan Loader 由图形驱动提供。
- Release Viewer 与独立 Engine 构建通过，Vulkan 配置的 CTest 通过 3/3。双后端回归对照同一 packed glTF 的线性 HDR 像素、镜像绕序、视锥和拾取。Vulkan 验证层烟测覆盖 IBL、阴影、六种效果和两次 resize。Shader 资源改动位于 `resources` 子模块。

## 清理 Base 的图形 API 依赖并收敛资源边界

- 外部图片、内嵌图、渲染附件和屏幕呈现原先使用不同的 OpenGL 纹理入口。现在 AssetManager 统一解码，RHI 提供显式格式、组合用途、上传跨度与共享或独占的资源对象。OpenGL 后端负责原生句柄与存储。
- 场景模型调用提供 AssetManager。模型导入成功时发布网格和新贴图，失败时释放本次上传，重试可以读到同路径的新版源文件。修正旧版 STB 的 PNM 解码所需的通道数输出参数。材质空槽显式解绑。
- 尺寸变化先验证新附件组及 FBO，从而保留失败前的目标和渲染尺寸。FBO 不完整时跳过相应 Pass，下游只消费本帧实际写入的资源。纹理上传区分遗留的 GL 错误和本次错误。
- resize 失败时，Viewer 原本会用新宽高比计算拾取和 Gizmo。帧输出现在携带实际投影，Viewer 显示旧尺寸帧时，Editor 按同一投影和窗口逻辑尺寸计算交互及叠加绘制。
- Motion Blur 原本在历史目标分配失败后只能等下一次 resize。现在仅在启用效果时成组分配，失败帧使用 Bloom，并以 500 毫秒为最小间隔重试。恢复后的首帧以当前画面建立历史。
- ShaderLibrary 保留 Pass、变体和热重载，经 RHI 创建 Shader。OpenGL 程序句柄和纹理具体实现均移到后端内部。公开的两类资源是 Shader 和 Texture2D。
- Mesh 实例交由渲染队列提交共享几何。删除旧网格上传和绘制入口、全局 RenderContext，以及现有 Shader 不消费的相机与灯光 UBO。方向光保留 CPU 配置，Renderer 持有阴影目标并生成共享光空间矩阵。
- Renderer 的绘制状态和 IBL 烘焙依赖留在现有渲染路径，后续随几何命令、附件视图及参数布局继续迁移。
- Release 构建、独立 Engine 构建、CTest（1/1）及 Git 差异检查通过。GPU 回归覆盖线性与 sRGB、行距上传、遗留 GL 错误、FBO 拒绝及重试、多附件 resize 中途失败、同路径模型导入重试，以及 Shader 热重载、阴影和 Bloom。Release Viewer 启动日志确认默认地板、阴影、IBL 和 FBO 正常。隐藏 OpenGL 场景覆盖了模型导入和材质实例覆盖。桌面输入被系统拒绝，文件对话框和交互换图尚未手工验收。
- 回归用实际帧像素校验宽高比变化时的 resize 回退及拾取，同步覆盖 2× framebuffer 缩放下的逻辑坐标。另注入第二张 Motion Blur 历史目标的分配失败，验证 Bloom 回退、无需再次 resize 的恢复，以及恢复首帧和下一帧的像素值。Viewer 启动烟测到达屏幕 Pass，Gizmo 手工拖拽未验收。

## 分离渲染引擎与模型查看器

- Engine 提供通用场景、渲染调度与 HDR 帧输出，Viewer 组装和呈现默认展示场景。Editor 通过场景和帧选项操作引擎。
- 交付验证运行 `cmake --build build --config Release`、`ctest --test-dir build -C Release --output-on-failure`（1/1）和 `git diff --check`，并构建关闭 Viewer 与测试的 Release Engine。隐藏 OpenGL 场景覆盖程序化地板与导入模型，Viewer 的视觉对照及文件对话框未手工复验。

### Viewer 默认地板走通用渲染队列

- 地板专用绘制绕过了场景登记和材质实例。Viewer 现在以普通 Mesh 创建木地板，模型和地板共用场景挂载入口。Editor 只在图片加载成功后替换地板实例的贴图。
- GPU 回归覆盖空场景清屏、地板在主队列和阴影队列各登记一次，以及材质覆盖的实例隔离。

### HDR 环境与 Shader 恢复

- 原先 Renderer 初始化时固定加载 Viewer 的 HDR。Scene 现在声明可选路径，Renderer 按路径复用 IBL，严格获取烘焙程序并检查各阶段。缺失或失败时清空采样槽，同一失败路径集中记录一次加载诊断。
- 严格查询会保留首次失败的 Shader 编译记录，并在文件改动或手动重载时重试。GPU 回归覆盖真实 HDR 烘焙和禁用、灯光调试首次缺失及恢复、Radial Blur 回退到 Bloom 及恢复。

### Renderer 帧选项、HDR 输出与跨帧历史

- 调用方通过 RenderFrameOptions 设置清屏色、后处理、时间和调试开关。Renderer 返回本帧最后成功阶段的借用 HDR 纹理，并保留其临时资源到下一次渲染或 resize。
- GPU 回归覆盖六种模式、图资源保留和缩放后的输出，以及 Motion Blur 的连续帧、场景和相机切换、镜头跳切及 resize 首帧。

### 可选灯光调试 Pass

- 场景中的调试灯光会污染材质 Bloom 输入。Editor 以 Light Markers 开关控制独立的调试 Pass，默认关闭。该 Pass 用已有深度测试遮挡，仅叠加场景颜色。
- GPU 回归覆盖默认 Pass 数量、标记可见性、深度遮挡、Bloom 贡献隔离以及 resize 后的共享附件。

### 场景所有权和独立 Engine 构建

- Scene 统一挂载、换父节点和摘除。渲染与拾取以场景树为数据来源，删除子树后不会留下独立登记。`BUILD_VIEWER` 选项允许独立构建 Engine。
- GPU 回归覆盖导入层级、父节点编辑、重复实例、摘除后的队列与拾取，以及拒绝循环和跨场景换父节点。

## 修复模型材质导入、纹理绑定与 PBR 计算

- 根因：失败图片仍开启通道、跨模型 embedded 缓存身份冲突、旧格式贴图语义猜测、颜色空间和 Alpha 契约缺失，以及 GGX 分母钳制失真。
- 实现：纹理有效性与 sRGB 缓存，完整模型图片身份，源 Mesh 共享，按格式导入因子，固定纹理槽，完整 Pipeline 状态与 Mask/Blend/双面处理，GGX/TBN/IBL sampler 修正；Inspector 增加 Alpha/双面控制。
- 补修：按最终材质实例和 Mesh 能力选择法线变体，统一 getPass 的 Handle 宏合并与去重。纹理 resize 保持 sRGB 格式并拒绝无效纹理。OpenGL 后端在关闭剔除时也设置正面绕序，双面材质的法线方向不再受上一绘制项影响。回归覆盖变体、纹理重分配和绘制状态切换。
- 验证：在 `build/verify-material-publish` 全新配置 VS 2019 x64 并构建 Release，`ctest --test-dir build/verify-material-publish -C Release --output-on-failure` 通过 1/1。回归运行了包含 Mask 和 Blend 的场景、后处理和 resize。已核对 `logs/material-regression/engine.log`，只有预期的缺图和坏图错误。主仓库和资源子模块均通过 Git 差异检查。
- 限制：多 UV/UV 变换、未压缩 embedded、蒙皮/transmission 未实现；旧 HEIGHT/AMBIENT 不再猜测为 normal/reflection；Phong 转换仍为近似，人工 UI 操作及多 GPU 未覆盖。见 MATERIAL_PIPELINE.md。


## 未提交 - 修正渲染架构与资源管理中的过时注释

- 改动类型：文档 / 注释维护
- 建议提交标题：`docs: 修正渲染架构与资源管理中的过时注释`

### 改动摘要

本轮只修正注释和架构文档，不改变运行时行为。重点同步 RenderGraph 依赖排序、EditorUI 职责、AssetManager 路径缓存状态、Example 输入层和当前 OpenGL 配置，删除已经移除的 NaN 旧实现注释。

### 具体改动

- 将 RenderGraph “顺序 Pass 容器”的过时说明改为“提交收集 + 资源依赖分析 + 稳定拓扑排序”。
- 明确 EditorUI 可以触发资源加载和 Shader 重载，但不拥有资源或渲染对象生命周期。
- 说明 AssetManager 当前路径统一尚未达到 canonical/大小写归一化级别。
- 删除 Example 中引用不存在 `io` 变量的 ImGui 模板注释，并明确输入层由应用侧维护鼠标捕获。
- 修正 OpenGL 4.2/GLSL 330 当前配置的说明，删除 MathUtil 已移除实现的旧注释。
- 同步 `ARCHITECTURE.md` 的 RenderGraph 描述，避免文档与代码实现冲突。

### 验证情况

- 项目源码和文档 UTF-8 检查通过。
- 过时注释关键字检索通过；第三方目录中的原始注释未修改。
- `git diff --check` 通过。

建议后续每次提交后按以下结构追加：

```md
## <提交短哈希> - <提交标题>

- 提交时间：
- 改动类型：功能 / 修复 / 架构 / 构建 / 文档 / 资源
- 改动摘要：
- 具体改动：
- 架构影响：
- 验证情况：
- 后续注意：
```

## 未提交 - 模块化 EditorUI 并规范第三方依赖边界

- 改动类型：编辑器架构 / 构建系统 / 第三方依赖整理
- 建议提交标题：`refactor: 模块化 EditorUI 并规范第三方依赖关系`

### 改动摘要

将 ImGui 从 `Example/main.cpp` 的临时示例式接入，重构为独立 `editor_ui` 开发工具 target。Example 只保留窗口、输入、场景初始化和帧驱动；引擎核心不依赖 ImGui。与此同时清理 Example 对 Assimp、GLAD、stb_image 等底层库的重复链接，让静态 `engine` target 自己传递它实际需要的依赖。

### 具体改动

- 新增 `src/Editor/EditorUI.h/.cpp` 和 `editor_ui` target，集中管理 ImGui 上下文、GLFW/OpenGL3 backend、模型与贴图文件选择、材质/后处理控制、RenderQueue 统计和 Shader 热重载面板。
- 删除 `src/Example` 内重复保存的 `imgui_impl_glfw.*`、`imgui_impl_opengl3.*` 和 loader 文件；改用 `src/3rdparty/imgui/backends` 中的官方 backend 源码，避免版本漂移。
- Example 的 CMake 源文件列表由 GLOB 改为显式 `main.cpp`，不会再把目录内临时 `.cpp` 自动编译进可执行程序。
- `example` 现在只链接 `engine` 和 `editor_ui`；`editor_ui` 负责 ImGui、ImGuiFileDialog、GLFW、GLAD 的工具层依赖。
- `engine` 公开传递 GLAD、stb_image、Assimp，修复静态库内部符号只能依赖上层重复链接才能解析的问题。
- 为现有平铺存放的 GLFW 头文件提供标准 `<GLFW/...>` 转发头，使官方 ImGui backend 可直接使用。

### 架构影响

形成 `example -> engine` 与 `example -> editor_ui` 两条明确边界。Engine 保持可在无编辑器环境中复用；EditorUI 是可选开发期层，未来可增加 Inspector、Asset Browser 和 Profiler，而不会继续膨胀 `main.cpp`。

### 验证情况

- CMake 重新生成通过。
- Debug `example` 构建通过。
- Release `example` 构建通过。
- 已保留原 Assimp DLL 自动部署逻辑；未改动用户的 `build_project.bat`。

### 后续注意

- 当前 GLFW / Assimp 仍使用仓库内预编译 Windows 库；后续可迁移到 vcpkg/Conan 或统一的 `third_party` 目录。
- Release 编译仍存在旧的 `MathUtil.cpp` 除零风险警告，和本次 UI/CMake 改造无关，应单独修复。

## 未提交 - 引入 RenderGraph 资源依赖与稳定拓扑排序

- 改动类型：渲染架构 / RenderGraph / 诊断 / 稳定性
- 建议提交标题：`feat: 引入 RenderGraph 资源依赖与稳定拓扑排序`

### 改动摘要

RenderGraph 2.0 阶段完成第一步：Pass 通过资源访问声明描述读写关系，Graph 在执行前构建依赖边并进行稳定拓扑排序，同时收集依赖和循环诊断统计。

### 具体改动

- 新增 `RenderGraphAccess` 和 `RenderGraphResourceAccess`。
- 保留旧版 `addPass(name, parameter, lambda)`，新增带资源声明的重载，支持渐进迁移。
- 使用写后读、读后写、写后写规则建立依赖边，最小提交下标优先保证无依赖 Pass 的稳定顺序。
- MeshRenderer 声明 `shadow.depth -> scene.color`，PostProcessRenderer 声明 `scene.color -> post.bloom -> post.*`。
- 增加 `RenderGraph::Stats`，并在 EditorUI 中显示 Pass、依赖边、重排和循环数量。
- 循环依赖时输出明确错误，并回退到原提交顺序。
- 将 MathUtil 的旧 `0 / 0` NaN 检测改为 `std::isnan`，消除 Release 编译除零警告。

### 架构影响

Renderer 仍然每帧创建临时 RenderGraph，但执行顺序已经由逻辑资源关系决定。下一阶段可以在不修改各个 Pass lambda 的情况下增加 RenderTarget 生命周期、复用和资源别名。

### 验证情况

- Debug `example` 构建通过。
- Release `example` 构建通过。
- MathUtil 除零警告已消失。
- RenderGraph 依赖声明和 EditorUI 统计面板编译通过。
- 保留旧 Assimp DLL 自动部署逻辑，未修改用户的 `build_project.bat`。

### 后续注意

- 当前资源 key 仍是逻辑字符串，下一步需要引入真正的 RenderGraph resource handle 和 RenderTarget Pool。
- 当前所有 Pass 仍在同一个 OpenGL 渲染线程执行，尚未引入异步或跨队列调度。

## 未提交 - 外置 Shader 并引入 Technique、Variant 与热重载

- 改动类型：渲染架构 / Shader 系统 / 开发工具 / 诊断
- 建议提交标题：`feat: 外置 Shader 并引入 Technique、Variant 与安全热重载`

### 改动摘要

完成 Shader System P2 阶段。所有运行时 Shader 源码迁移到 `resources/shaders/`，ShaderLibrary 从单一名称缓存升级为 Technique、Pass、Variant program 缓存；Renderer 支持基于文件时间戳的自动热重载，编译失败时保留上一版 program，不再因编辑中的语法错误导致黑屏。

### 具体改动

- `Shader::compileAndReplace()` 先编译候选 program，全部成功后才替换当前 OpenGL ID。
- `ShaderTechniqueDesc / ShaderPassDesc / ShaderPassType` 描述 Technique 与 Forward、Shadow、Debug pass。
- program key 由 Technique、Pass 和排序后的 defines 共同组成，避免相同 Variant 重复编译。
- `ShaderHandle` 增加 defines；法线贴图材质自动加入 `MATERIAL_NORMAL_MAP` Variant。
- 迁移 PBR、DepthOnly、LightDebug、Screen、IBL、Bloom 和全部后处理 GLSL 到外置资源文件。
- Renderer 每 500ms 检查文件时间戳；同一失败版本只报错一次，再次保存或手动 Reload 后重试。
- PostProcessRenderer 与 IBLSystem 改为通过 AssetManager/ShaderLibrary 获取共享 Shader program。
- ImGui 新增 Shader System 面板，显示 Technique、Program、Variant、成功/失败重载次数，并提供手动 Reload 按钮。

### 架构影响

Material 仍然只保存纯数据和 ShaderHandle，不持有 OpenGL program。ShaderLibrary 成为源码定位、Technique/Pass 解析、Variant 编译缓存和热重载的唯一入口；Shader 对象地址在热重载期间保持稳定，因此 GraphicsPipeline 和 Renderer 中已有引用不失效。

### 验证情况

- Debug 与 Release 构建通过。
- 默认场景运行 8 秒，全部外置 Shader 成功加载，无 Shader/FBO/高优先级 OpenGL 错误。
- 热重载成功测试通过。
- 非法 GLSL 测试输出明确编译错误，进程保持运行并继续使用上一版 program。
- 同一份非法 GLSL 等待 3 秒只产生 1 次编译失败和 1 次回退日志，确认失败版本不会每 500ms 重试刷屏。
- 修复文件后自动恢复成功；临时测试内容已撤回。
- 自动加载带法线贴图的 `backpack.obj` 验收时成功创建 `engine/default-lit#forward+MATERIAL_NORMAL_MAP`，确认 Variant 缓存链路真实生效；测试启动代码已撤回。
- 项目介绍 PPT 已覆盖更新为 17 页，并检查 Shader System、诊断、路线图和结论页，无中文乱码或明显文字溢出。

### 后续注意

- Technique 路径目前在 C++ 注册，后续可增加 `.technique.json` 和 `#include` 依赖追踪。
- 热重载必须发生在持有有效 OpenGL Context 的渲染线程；当前由 Renderer 每帧安全调用。

## 未提交 - 构建基于 Bounds 的 RenderQueue 与视锥裁剪流程

- 改动类型：渲染架构 / 内存优化 / 性能优化 / 渲染流程
- 建议提交标题：`feat: 构建基于 Bounds 的 RenderQueue 与视锥裁剪流程`

### 改动摘要

本提交完成渲染队列 P1 阶段的完整基础链路。首先引入统一 `Bounds`，在模型导入阶段计算共享局部包围盒，并移除正常模型实例重复保存的 CPU 顶点/索引；随后在 Scene 与 MeshRenderer 之间新增 `RenderItem / RenderQueue / RenderQueueBuilder` 提交层，根据世界包围盒执行视锥裁剪、透明分类和渲染排序。MeshRenderer 不再直接遍历 Scene 的 GameObject/Mesh 容器。

### 具体改动

- 新增 `Base/Bounds.h`，提供 AABB 有效性检查、点扩展、中心、半尺寸以及局部 AABB 到世界 AABB 的矩阵变换。
- `MeshAsset` 在 Assimp 顶点导入阶段计算 `localBounds`，避免实例化后重复遍历顶点。
- 正常共享资源路径下，`Mesh` 实例不再复制 `MeshAsset::vertices/indices`，只保存 Bounds、材质和 MeshResource 引用。
- 没有 `AssetManager/MeshResource` 的旧式 fallback 仍复制 CPU 几何并上传，保持兼容。
- 旧 `Renderable::calculateCenter()` 改为读取 Bounds，不再依赖实例顶点副本。
- 新增 `RenderItem`，保存 Mesh/MeshResource、MaterialAsset、世界矩阵、世界 Bounds、距离和阴影标记。
- 新增 `Frustum`，从 ViewProjection 提取六个平面并执行 AABB 裁剪。
- 新增 `RenderQueue` 与 `RenderStats`，记录 submitted、visible、culled、shadow、opaque、transparent 和可见三角形数量。
- 新增 `RenderQueueBuilder`，负责场景收集、世界 Bounds 计算、裁剪、材质透明分类和排序。
- 不透明队列按 Shader、Material、MeshResource、距离排序；透明队列按距离从远到近排序。
- Shadow pass 改为消费 `shadowCasters`；Forward PBR pass 分别消费 opaque 和 transparent 队列。
- 透明阶段保持深度测试并关闭深度写入，绘制完成后恢复。
- `Mesh` 增加 `castShadows / receiveShadows` 实例标记。
- RenderGraph pass 通过 `shared_ptr<RenderQueue>` 持有当前帧提交数据，避免延迟执行 lambda 引用局部变量。
- 没有主方向光时不再跳过整个场景 pass，仍可使用 IBL、点光源和 Emissive。
- Example 的 ImGui 增加 Render Statistics 面板。
- 更新项目介绍 PPT 及生成脚本：总体架构加入 RenderQueue，帧流程加入 Build Queue，模型资源页改为当前 MeshResource/Bounds 状态，并新增 Bounds 与 RenderQueue 专题页。
- 路线图将 P0 MeshResource、P1 RenderQueue 标记为已完成，下一阶段调整为 Shader 外置、Technique/ShaderPass、Variant 与热重载。

### 架构影响

模型几何现在形成清晰的三层关系：

```text
MeshAsset：共享 CPU 几何 + local Bounds
    -> MeshResource：共享 GPU VAO/VBO/IBO
    -> Mesh 实例：Bounds + MaterialAsset + MeshResource 引用
        -> RenderItem：当前帧世界矩阵、world Bounds 与渲染标记快照
            -> RenderQueue：Shadow / Opaque / Transparent
```

Scene 继续管理“世界中有哪些对象”，RenderQueueBuilder 负责把场景实例转换为当前帧渲染数据，MeshRenderer 只消费已经分类和排序的队列。这为后续 Shader Technique、LOD、实例化渲染、方向光阴影视锥裁剪和稳定 Entity Handle 提供了明确接入点。

### 验证情况

- `git diff --check`：通过。
- Debug 与 Release 构建：通过。
- 默认场景运行 8 秒：通过，没有 Shader 编译/链接失败、Framebuffer incomplete、HIGH severity 或 `[ERROR]`。
- 临时单模型加载测试：成功导入 `cat_mask.fbx` 的 5469 个顶点和 30864 个索引并创建共享 MeshResource。
- 临时创建两个 `cat_mask.fbx` 实例并将一个移动到视锥外：`submitted=2`、`visible=1`、`culled=1`。
- 两个实例仍只上传一次 MeshResource，第二次模型加载命中 Model cache。
- 可见实例统计为 10288 个三角形。
- 临时测试代码已撤回，不改变 Example 默认场景。
- 本轮新增及修改文件严格 UTF-8 解码通过，无非法字节或替换字符。
- 重新生成 16 页 `RenderEngine_Project_Overview.pptx`，并通过 PowerPoint 导出 PNG 全页检查，无明显文本溢出或中文乱码。
- 新版 PDF 已覆盖原 `RenderEngine_Project_Overview.pdf`，并校验源文件与覆盖结果 SHA-256 一致；临时 `_updated` 文件已删除。

### 后续注意

- Shadow caster 当前未按相机视锥裁剪是有意设计；下一步应使用方向光阴影视锥或 cascade 范围裁剪。
- 透明分类目前根据 `Material::opacity`，后续导入 glTF alphaMode 后应区分 Opaque、Mask 和 Blend。
- `RenderItem` 当前保留短生命周期 `Mesh*` 观察引用，待 Scene 所有权迁移为 Handle/Generation 后可改为稳定句柄。

## 未提交 - 补充核心源码中文注释并统一编码

- 改动类型：文档 / 可维护性 / 构建稳定性
- 建议提交标题：`docs: 补充核心渲染链路中文注释并统一源码编码`

### 改动摘要

为最近十次提交涉及的资源、场景、渲染、后处理和示例入口补充中文架构注释，解释 CPU 资产与 GPU 资源的边界、场景与 Renderer 的职责、材质绑定、RenderTarget 生命周期以及 IBL 预计算流程。本轮不改变渲染行为，只提升代码可读性和后续维护效率。

### 具体改动

- `AssetManager`、`AssetTypes`、`Model`、`Mesh`、`MeshResource`：说明模型导入、资源缓存、GPU 上传和共享所有权。
- `Material`、`MaterialSystem`、`ShaderLibrary`、`MeshRenderer`：说明材质数据、ShaderHandle 解析和 pass 绑定关系。
- `Scene`、`Renderable`、`Transform`、`Camera`、`Light`：说明场景树、节点矩阵、相机输入和阴影空间职责。
- `RenderTarget`、`RenderGraph`、`PostProcessRenderer`、`IBLSystem`、`Renderer`、OpenGL RHI：说明渲染目标、顺序 pass、后处理和 IBL 生命周期。
- `Example/main.cpp`：说明窗口 resize 转发以及 OpenGL Context 销毁前的资源释放顺序。
- 新增 `.editorconfig` 与 `.gitattributes`，统一源码、CMake、批处理和 Markdown 为 UTF-8，约束换行和 Git 工作树编码。
- MSVC 的 Engine/Example target 显式启用 `/utf-8`；历史含中文注释的 Scene、Renderable 文件已转换为 UTF-8。

### 编码与验证

- UTF-8 严格解码检查：本轮修改的源码/文档文件均通过，无非法字节和 `U+FFFD` 替换字符。
- `git diff --check`：通过。
- Debug/Release 构建：均已通过，未出现 C4819 或中文编码导致的级联语法错误。
- Release 程序运行 8 秒：进程保持正常，日志中未发现 Shader 编译/链接失败、Framebuffer incomplete、HIGH severity 或 `[ERROR]`。
- Git clean 编码转换检查：通过，`.gitattributes` 的 UTF-8 工作树规则可正常处理本轮文件。

### 后续注意

- 编辑器应遵循 `.editorconfig`；如果终端仍显示 `ç›®`、`æ¨¡åž‹` 等文本，那是终端代码页显示问题，不代表文件编码损坏。
- 新增源文件必须保存为 UTF-8，并避免使用本地 ANSI/GBK 保存。

## 未提交 - 引入 RenderTarget 统一渲染目标资源

- 改动类型：渲染架构 / GPU 资源生命周期 / 后处理 / 文档
- 建议提交标题：`refactor: 引入 RenderTarget 统一管理渲染目标`

### 改动摘要

新增 `RenderTargetDesc / RenderTarget`，统一管理 framebuffer 的颜色、深度/模板 attachment、纹理所有权和动态尺寸。主场景 HDR 目标和全部后处理目标完成迁移，删除 Renderer 中分散的裸纹理字段和手工 delete；Bloom 各级 pass 改为使用实际 RenderTarget 尺寸设置 viewport 与 texel size。

### 具体改动

1. 新增 RenderTarget 抽象

- `RenderTargetDesc` 描述名称、宽高、color attachment 和可选 depth/stencil attachment。
- attachment 描述包含纹理格式、Sampler、clear action、clear color/depth/stencil。
- `RenderTarget` 通过 `RenderContext` 创建纹理，用 `std::unique_ptr<Texture2D>` 管理生命周期。
- `FrameBufferInfo` 只保留指向 attachment 的非拥有指针，供 RHI 创建和绑定 FBO。
- 提供统一 `resize()`、color/depth texture 查询以及实际宽高查询。
- 禁止复制 RenderTarget，防止 GPU 资源所有权被隐式复制。

2. 主场景与后处理迁移

- `MeshRenderer` 构造函数显式接收 `RenderContext&`。
- 原主场景 FBO 和 color/depth 裸纹理合并为 `sceneTarget_`。
- highlight、5 级 downsample、5 级 upsample、Bloom composite 全部改为 RenderTarget。
- Radial、Motion A/B、Cartoon、Ripple 全部改为 RenderTarget。
- 删除十余个裸 `Texture2D*` 所有权字段和手工析构列表。
- 输出纹理通过 `targetForEffect()` 统一查询。

3. Bloom 尺寸修正

- 每一级 downsample/upsample viewport 使用目标自身 width/height。
- Shader 的 `textureSize` 使用实际目标尺寸的倒数。
- 极小窗口下 mip 尺寸至少为 1，避免 viewport 为 0 或与纹理存储不一致。

4. 文档

- 重写 README，补充项目定位、构建方式、运行日志和功能列表。
- 新增 `docs/ARCHITECTURE.md`，整理完整分层、帧流程、资源流程、PBR/IBL 原理、本轮架构改动、C++ 知识点、现存问题和后续路线。

### 原理与架构影响

RenderTarget 把“Framebuffer 使用哪些纹理”和“这些纹理由谁创建、resize、释放”收敛为一个对象。上层 pass 只消费目标，不再同时维护 FBO 描述和纹理所有权。显式注入 `RenderContext&` 也减少了新代码对全局 singleton 的依赖，为后续 RenderTargetPool、RenderGraph transient resource 和多图形后端继续演进提供基础。

### 验证情况

- CMake 重新配置：通过。
- Debug 构建：通过。
- Release 构建：通过。
- 默认场景运行 8 秒：通过。
- Bloom 完整链路运行 8 秒：通过，运行时 framebuffer id 2-14 正常创建。
- `1919 × 1009` 与 `800 × 600` 连续 resize：通过。
- 未出现 Shader compile/link、Framebuffer incomplete 或高优先级 OpenGL 错误。
- `git diff --check`：通过。

### 后续注意

- Shadow 和 IBL 内部临时 framebuffer 尚未迁移，因为 cubemap/mip/face attachment 需求需要先扩展 RenderTarget 描述。
- 本阶段已增加可共享的 GPU `MeshResource`，避免同一 ModelAsset 多实例重复创建 VAO/VBO/IBO。

## 未提交 - 增加可共享 MeshResource 与 GPU 资源缓存

- 改动类型：渲染架构 / GPU 资源管理 / 性能优化 / 诊断
- 建议提交标题：`perf: 缓存共享 MeshResource 避免重复上传 GPU`

### 改动摘要

将模型导入得到的 CPU `MeshAsset` 与运行时 GPU 资源分开。`AssetManager` 在模型首次加载时创建并缓存 `MeshResource`，多个 `Mesh` 实例共享同一组 VAO/VBO/IBO；Transform、Material 和场景对象仍保持实例级/资产级职责。

### 具体改动

- 新增 `Renderer/MeshResource.h/.cpp`，封装 GPU buffer 创建、顶点布局、绘制和 RAII 释放。
- `MeshAsset` 与 `Mesh` 增加共享 `MeshResource` 引用。
- `AssetManager` 增加 `meshResourceCache_`、`loadMeshResource()` 和资源统计接口。
- 模型资源 key 使用规范化模型路径和 mesh 索引，避免不同实例重复上传。
- 记录上传次数、缓存命中次数、顶点数、索引数和 GPU buffer 字节数。
- 无 AssetManager 的旧式 Model 构造保留实例上传 fallback，兼容旧调用路径。
- 修正旧 Mesh fallback 中 index buffer 的释放接口，并清理 size_t 到 RHI 整数参数的编译警告。

### 原理与架构影响

```text
ModelAsset -> MeshAsset（CPU 顶点/索引）
          -> MeshResource（共享 GPU VAO/VBO/IBO）
          -> Mesh 实例（Transform + Material 引用）
```

资源生命周期由 `shared_ptr` 表达：AssetManager 和 MeshAsset 持有资源所有权，Mesh 实例只共享引用；当最后一个场景实例和 AssetManager 缓存释放后，MeshResource 自动删除 GPU 对象。

### 验证情况

- Debug / Release 构建：通过。
- 同一 `cat_mask.fbx` 创建两个实例：首实例约 `16.6 ms`，缓存实例约 `0.35 ms`。
- 日志确认 `Model cache hit`、`resources=1`、`uploads=1`。
- GPU buffer 统计：`vertices=5469`、`indices=30864`、`gpuBufferBytes=429720`。
- 默认运行日志无 Shader 编译错误、Framebuffer incomplete 或高优先级 OpenGL 错误。
- 临时双实例测试代码已恢复，不改变 Example 默认场景。

### 后续注意

- 当前 Mesh 实例仍保留 CPU 顶点/索引副本，下一步应改为共享只读 CPU Geometry 或仅保存包围盒数据。
- 修复 Example 退出顺序：所有 OpenGL-backed 资源在 GLFW Context 销毁前释放，避免 MeshResource RAII 析构访问失效 Context。

## ce6a322 - 修复模型节点变换并完善相机与窗口适配

- 提交时间：2026-08-05 20:32:20 +0800
- 完整提交：`ce6a322bcd16a1cbbb7354d3df8d2033d01f8c7f`
- 改动类型：模型导入 / 相机控制 / 渲染修复 / 窗口适配

### 改动摘要

修复 Assimp 节点局部矩阵在 `ModelAsset` 和场景实例化流程中丢失的问题；增加 Q/E 世界空间垂直相机移动；完善窗口 resize 链路，使投影矩阵、主场景 HDR/Depth 纹理和全部后处理纹理随 framebuffer 尺寸同步调整，避免最大化或改变窗口尺寸后画面被拉伸。

### 具体改动

1. 模型节点变换

- `ModelNodeAsset` 增加 `localTransform`，保存 Assimp 节点的 `aiNode::mTransformation`。
- 补充 Assimp 矩阵到 GLM 矩阵的正确转换，并在 `Model::instantiateNode()` 中应用到场景对象。
- `Transform` 增加源局部矩阵，最终局部矩阵按“运行时 TRS × 导入节点矩阵”组合，避免运行时编辑覆盖模型文件自带变换。
- `ModelAsset` 增加 `transformedNodeCount` 导入诊断；使用 `cat_mask.fbx` 验证得到 `transformedNodes=1`。

2. 相机输入

- `Camera_Movement` 增加 `UP` 和 `DOWN`。
- Q 键沿世界 Y 轴上升，E 键沿世界 Y 轴下降。
- 垂直移动继续使用 `MovementSpeed` 和 `deltaTime`，与原有相机移动速度保持一致。

3. 动态窗口尺寸

- `Texture2D` 增加 `resize()`，在保留 OpenGL texture ID 的情况下重新分配纹理存储。
- `Renderer::resize()` 更新 `RenderContext` 尺寸，并把新尺寸传递给 `MeshRenderer` 和 `PostProcessRenderer`。
- 主场景 HDR color/depth 纹理以及 Bloom、downsample、upsample、radial、motion、cartoon、ripple 后处理纹理全部同步 resize。
- 相机投影宽高比改为使用实时 framebuffer 宽高，不再固定为 `800 / 600`。
- GLFW framebuffer size callback 除更新 viewport 外，同时通知 `Renderer` 重建相关渲染目标。
- resize 完成后输出尺寸日志，便于定位窗口与渲染目标不一致的问题。

### 架构影响

- 窗口尺寸变化由应用层 callback 统一传入 `Renderer`，再由 `Renderer` 分发给各渲染模块，避免 Example 直接操作各个 framebuffer 资源。
- `Transform` 明确区分模型导入产生的源节点矩阵与运行时 TRS，为后续动画、层级变换和编辑器操作保留清晰边界。
- 当前 resize 仍通过各渲染器主动重分配纹理；后续引入 RenderTargetPool 或完善 RenderGraph 资源系统后，可集中管理瞬时渲染目标。

### 验证情况

- Debug 构建：通过。
- Release 构建：通过。
- `git diff --check`：通过。
- 最大化窗口实测 framebuffer 尺寸为 `1920 × 1009`，主场景显示比例正常。
- Bloom 后处理完成窗口最大化验证。
- 未发现 framebuffer incomplete、Shader compile/link 或 OpenGL 功能错误。
- 验证使用的临时模型自动加载和 Bloom 默认开启代码均已恢复，不包含在待提交改动中。

### 后续注意

- 下一阶段应将 framebuffer/texture 尺寸依赖进一步收敛到统一的 RenderTarget 或 RenderGraph 资源描述中，减少每个 renderer 独立维护 resize 列表的成本。

## d88465d - 完善 PBR IBL 与多格式模型材质导入

- 提交时间：2026-08-04 14:18:29 +0800
- 完整提交：`d88465d94713dd176ac1117bcde36a8c7c921083`
- 改动类型：渲染功能 / 材质导入 / 阴影修复 / 示例工具 / 构建部署 / 文档

### 改动摘要

本轮将默认 lit pass 切换至完整的 metallic-roughness PBR，并补齐 IBL 环境光、HDR tone mapping、方向光阴影稳定性和有限范围点光。模型导入同时支持 glTF/GLB 原生 PBR 材质与旧式 specular-gloss 材质转换；示例程序的模型选择窗口默认展示 OBJ、FBX、GLB、GLTF、DAE。

### 具体改动

1. PBR 与 IBL

- 新增 `IBLSystem`：从 HDR 环境贴图生成 environment cubemap、irradiance map、prefiltered environment map 和 BRDF LUT。
- `engine/default-lit` 使用 GGX/Smith/Fresnel metallic-roughness BRDF，同时叠加方向光、点光、阴影和 IBL。
- 屏幕 pass 改为 exponential tone mapping + sRGB gamma；Example 提供 Exposure 调节，默认值为 `1.35`。

2. 材质导入与资源复用

- `Material` 保持纯数据对象，`MaterialSystem` 统一绑定参数及纹理；材质不再持有 Shader 或直接发起 GL 调用。
- GLB/GLTF 或明确声明 PBR 数据的材质使用模型自带的 base color、metallic、roughness 及合并 metallic-roughness 贴图；正确按 glTF 语义读取 G=roughness、B=metallic。
- 非 PBR 模型使用引擎默认材质因子：`metallic=0`、`roughness=0.5`，同时仍读取基础色、法线、AO、发光等兼容贴图。
- 旧式 specular-gloss 材质可转换：`map_Kd`→base color，`map_Bump`→normal，`map_Ks + Ks`→dielectric F0，`map_Ka`→IBL 反射遮罩，`Ns`→感知 roughness。nanosuit 的 `Ns=96.078` 转换结果约为 `0.143`。
- 按 Assimp 源材质索引只创建一次 `MaterialAsset`，同一模型内的多个 mesh 共享材质资源。
- 重建法线贴图 TBN 的正交基与手性，减少导入模型因切线空间失真造成的异常高光。

3. 灯光、阴影与泛光

- 方向光 shadow bias 改为使用恒定的 `-light.direction`；正交阴影范围扩大至 `±38`，并在 shadow pass 设置 viewport、polygon offset 及状态恢复。
- `PointLight` 增加平滑衰减的有限 `range`，低强度点光不再远距离染色场景。
- 灯光调试 cube 的 HDR 可见亮度与真实照明强度分离，保留 Bloom 效果。

4. 工具与构建

- 模型选择器默认过滤 `.obj,.fbx,.glb,.gltf,.dae`。
- 构建后自动复制运行时 Assimp DLL；忽略运行日志及 ImGui 本地布局文件。

### 验证情况

- `cmake --build build --config Debug`：通过。
- `cmake --build build --config Release`：通过。
- `git diff --check`：通过。

### 后续注意

- 真实透明玻璃仍未实现 glTF alpha mode、transmission、IOR、thickness；Glass 当前是旧式不透明 specular-gloss 近似。

## bfbdc98 - 调整架构

- 提交时间：2026-07-14 17:51:52 +0800
- 完整提交：`bfbdc983f8607494633c20756b3d666e86762db5`
- 改动类型：架构调整 / 资源管理 / 渲染流程整理 / 生命周期修复

### 改动摘要

本次提交把项目从“示例程序直接拼装渲染流程”的结构，调整为更接近小型渲染引擎的分层结构：

- `Scene` 负责场景对象、模型、灯光等场景数据的生命周期。
- `Renderer` 负责每帧组织渲染流程。
- `MeshRenderer` 从“持有场景的渲染器”调整为由 `Renderer` 调用的 mesh pass。
- `AssetManager` 负责统一资源根目录、路径解析和贴图生命周期。
- `RenderGraph` 修复 pass 对象每帧泄漏的问题。
- `PostProcessRenderer` 按当前选择的效果追加 pass，避免选择一个后处理时执行全部后处理。

### 具体改动

1. 新增 `AssetManager`

新增文件：

- `src/Engine/Base/AssetManager.h`
- `src/Engine/Base/AssetManager.cpp`

职责：保存项目资源根目录，统一处理相对路径和绝对路径，并用 `std::unique_ptr<Texture2D>` 管理加载出的贴图对象。

原因：之前资源路径分散在 `main.cpp`、`MeshRenderer`、`BasePassRenderer` 中，并且存在 `D:/...`、`E:/...` 这类硬编码路径。集中到 `AssetManager` 后，资源入口更清晰，也为后续模型、材质、Shader 缓存打基础。

2. 新增 `Renderer`

新增文件：

- `src/Engine/Renderer/Renderer.h`
- `src/Engine/Renderer/Renderer.cpp`

职责：持有 `MeshRenderer` 和 `PostProcessRenderer`，每帧创建并执行 `RenderGraph`，调用 `Scene::Update()`，组织 mesh pass 和后处理 pass。

原因：之前主循环直接拼接 `Scene`、`MeshRenderer`、`PostProcessRenderer` 和 `RenderGraph`，导致 `main.cpp` 同时负责窗口、输入、UI、场景、渲染流程和后处理选择。新增 `Renderer` 后，应用层只需要调用 `renderer->render(*scene, camera, useEffect)`。

3. 调整 `MeshRenderer` 与 `Scene` 的关系

修改文件：

- `src/Engine/Renderer/MeshRenderer.h`
- `src/Engine/Renderer/MeshRenderer.cpp`

主要变化：移除 `MeshRenderer::scene_`；`render` 和 `addShadowPass` 改为显式接收 `Scene&`；新增 `setFloorTexture(Texture2D*)`；方向光改为每帧从 `Scene` 查询，并在没有主方向光时提前返回；移除构造函数中的地板贴图绝对路径加载。

原因：`MeshRenderer` 不应该拥有或长期保存 `Scene*`。更合理的方向是：`Scene` 管“世界里有什么”，`Renderer/MeshRenderer` 只在当前帧读取场景数据并提交绘制。

4. 调整 `PostProcessRenderer` 执行策略

修改文件：

- `src/Engine/Renderer/PostProcessRenderer.h`
- `src/Engine/Renderer/PostProcessRenderer.cpp`

主要变化：`render` 增加 `effectNo` 参数；Bloom 仍作为公共前置 pass；只有当前选择的效果会追加对应 pass；各 pass 在自己的 lambda 内设置对应 shader；Motion Blur 输出改为返回最近一次写入的 framebuffer；析构函数释放后处理创建的贴图资源。

原因：之前只要选择任意后处理，就会把 Bloom、Radial、Motion、Cartoon、Ripple 全部执行一遍，最终只是显示其中一个结果。这会造成 GPU 浪费，也让效果之间产生隐式依赖。

5. 修复 `RenderGraph` pass 生命周期

修改文件：

- `src/Engine/Renderer/RenderGraph/RenderGraph.h`
- `src/Engine/Renderer/RenderGraph/RenderGraph.inl`
- `src/Engine/Renderer/RenderGraph/RenderGraphPass.h`

主要变化：`passes` 从 `std::vector<RenderGraphPass*>` 改为 `std::vector<std::unique_ptr<RenderGraphPass>>`；`addPass` 创建的 pass 交给 `unique_ptr` 管理；补上 `#define RenderGraph_h`。

原因：之前每帧创建局部 `RenderGraph`，每个 pass 通过 `new RenderGraphExecutePass` 创建，但析构时没有释放。改成 `unique_ptr` 后，`RenderGraph` 生命周期结束时会自动释放所有 pass。

6. 调整 `Scene` 生命周期管理

修改文件：

- `src/Engine/Base/Scene.h`
- `src/Engine/Base/Scene.cpp`

主要变化：`Scene` 增加析构函数，释放 `lights`、`models`、`root`；`createModel` 中保存 `Model*` 到 `models`，并处理模型加载失败。

原因：之前 `Scene` 创建了 `root`，`createModel` 创建了 `Model`，但 `Scene` 析构是默认实现，导致场景对象和模型对象没有明确释放。

7. 修复部分资源释放问题

修改文件：

- `src/Engine/Base/Renderable.h`
- `src/Engine/Base/Mesh.cpp`

主要变化：`GameObject` 析构时释放组件、mesh、子对象；`Mesh` 析构时用 `deleteVertexArray` 删除 VAO；`Mesh` 释放 `material`；bitangent 顶点属性 location 从 `3` 改为 `4`，避免与 tangent 共用同一个 attribute location。

8. 调整 `Example/main.cpp`

修改文件：

- `src/Example/main.cpp`

主要变化：新增 `findProjectRoot()`；创建 `AssetManager` 和 `Renderer`；移除主流程中手动创建和连接 `MeshRenderer`、`PostProcessRenderer`；主循环改为调用 `renderer->render(*scene, camera, useEffect)`；ImGui 文件选择默认目录改为通过 `AssetManager::resolvePath` 获取；切换地板贴图时通过 `AssetManager` 加载，再传给 `MeshRenderer`。

原因：示例层仍负责窗口、输入、ImGui 和最终 blit，但内部渲染流程不应继续散落在 `main.cpp`。这次改动先把“每帧怎么画”的职责移入 `Renderer`。

9. 调整 `BasePassRenderer` 资源路径

修改文件：

- `src/Engine/Renderer/BasePassRenderer.cpp`

主要变化：将 `E:/learnRenderC++/...` 这类绝对路径改为相对资源路径。

原因：减少本机路径依赖。该类目前更像早期实验代码，后续可以考虑删除、合并或改造成标准 pass。

### 架构影响

本次提交建立了新的基础依赖方向：

```text
Example / Application
  -> Renderer
  -> Scene
  -> AssetManager

Renderer
  -> MeshRenderer
  -> PostProcessRenderer
  -> RenderGraph
  -> RenderContext

MeshRenderer
  -> 读取 Scene
  -> 通过 RenderContext 提交绘制

Scene
  -> 管理 GameObject / Model / Light

AssetManager
  -> 管理资源路径和 Texture2D 生命周期
```

比之前更清晰的点：

- `Scene` 不再被 `MeshRenderer` 长期持有。
- `main.cpp` 不再直接拼完整渲染图。
- 资源路径不再散落在多个渲染类里。
- 后处理 pass 不再全部无条件执行。
- `RenderGraph` 不再每帧泄漏 pass。

### 验证情况

已做：

- 检查提交 diff 和文件变更。
- `git diff --check` 通过。
- 清理了临时构建目录。

未完成：

- 当前环境没有可用的 Visual Studio 17 2022 实例。
- 当前环境也没有 Ninja / C++ 编译器，因此未能完成实际编译验证。

建议在安装 VS2022 的环境中执行：

```bat
build_project.bat
cmake --build build --config Debug
```

### 后续注意

- `RenderContext::getInstance()` 仍然存在，后续应逐步改成显式依赖注入。
- `Texture2D`、`Material` 等 Base 层仍直接调用 OpenGL API，RHI 抽象还没有完全隔离。
- `Scene` 现在开始承担对象生命周期，但仍使用裸指针；后续建议继续迁移到 `std::unique_ptr`。
- `main.cpp` 仍负责最终屏幕 blit，后续可以抽成 `PresentPass`。
- `BasePassRenderer` 仍保留较多实验代码，后续应决定保留、删除或重构。
## e6cec59 - 完善模型与材质资源加载流程

- 提交时间：2026-07-17 17:15:14 +0800
- 完整提交：`e6cec596bd425fd90b75d2459e492015edcb4265`
- 改动类型：资源管理 / 模型导入 / 材质贴图流程 / 架构演进

### 改动摘要

本次改动把模型导入后的贴图加载流程从 `Model` 内部直接创建 `Texture2D`，调整为优先通过 `AssetManager` 统一解析、缓存和管理。这样 OBJ、FBX、GLB 等格式导入后，材质贴图能进入统一资源系统，后续也更容易扩展模型缓存、异步加载和资源热重载。

### 具体改动

1. `Texture2D` 支持从内存中的压缩图片创建纹理。

- 新增 `Texture2D(const unsigned char* encodedData, int dataSize)`。
- 使用 `stbi_load_from_memory` 解码 GLB 等格式中的 embedded image。
- 文件和内存图片统一解码为 RGBA，避免 1/2/3/4 通道分支遗漏。
- 修正 `stbi_load` 的释放方式，从 `delete[]` 改为 `stbi_image_free`。

2. `AssetManager` 从简单的贴图持有者升级为贴图缓存入口。

- `loadTexture2D` 返回 `std::shared_ptr<Texture2D>`。
- 使用 `textureCache_` 按解析后的路径缓存贴图。
- 新增 `loadEmbeddedTexture2D`，用于加载并缓存 GLB 内嵌贴图。

3. `Model` 改为通过 `AssetManager` 加载材质贴图。

- 保留旧构造 `Model(path)`，新增 `Model(path, AssetManager*)`。
- `Scene::createModel` 会把 `AssetManager` 传给 `Model`。
- 材质贴图加载支持：BaseColor/Diffuse、Normal/Height、Specular、Metallic、Roughness、AO、Emissive。
- 支持 Assimp embedded texture：例如 GLB 中常见的 `*0`、`*1` 内嵌 PNG/JPEG。
- 修复 mesh 没有 normal 时仍直接访问 `mesh->mNormals[i]` 的风险。

4. `Scene` 接入资源系统。

- 新增 `Scene::setAssetManager(AssetManager*)`。
- `createModel` 创建 `Model` 时传入资源管理器。
- `Example/main.cpp` 在创建 `Scene` 后设置 `assetManager`。

### 架构影响

新的模型资源流向变为：

```text
Scene::createModel(path)
  -> Model(path, AssetManager*)
  -> Assimp 导入 OBJ / FBX / GLB
  -> Mesh + Material
  -> Material 通过 AssetManager 获取 Texture2D shared_ptr
  -> AssetManager 负责路径解析、缓存、embedded texture 解码入口
```

这比之前更适合中小型渲染引擎继续扩展，因为资源创建入口从模型解析逻辑里抽出来了，材质不再依赖每个 `Model` 私有的弱引用缓存。

### 后续注意

- 当前仍然是“导入时同步上传 GPU 纹理”，还没有拆分 CPU asset 和 GPU resource。
- GLB 的 uncompressed embedded texture 目前只提示不支持，常见 GLB 内嵌 PNG/JPEG 已覆盖。
- PBR factor 的读取需要根据当前 Assimp 版本封装兼容宏；本次先加载 PBR 贴图通道。
- 后续建议继续新增 `ModelAsset / MeshAsset / MaterialAsset`，让 `Scene` 只引用资源句柄，而不是直接拥有导入产物。

## 待提交 - 重构模型资产与材质 Shader 绑定架构

- 改动时间：2026-07-17
- 建议提交标题：`重构模型资产与材质 Shader 绑定架构`
- 改动类型：架构调整 / 资源缓存 / 材质系统 / 渲染流程整理

### 改动摘要

本次改动继续把项目往中小型渲染引擎方向推进：`Material` 不再直接持有 `Shader` 或执行 GL 绑定，模型导入结果拆成 `ModelAsset / MeshAsset / MaterialAsset`，`Scene` 只保存模型资产引用并实例化运行时 `GameObject`，同一路径模型通过 `AssetManager` 缓存，避免重复导入。

### 具体改动

1. `Material` 改为纯材质数据。

- 移除 `Material` 内部的 `Shader` 成员、`generateShader()` 和 `setUniform()`。
- 保留贴图、颜色、金属度、粗糙度、高光、透明度等材质属性。
- 新增 `MaterialAsset`，用于承载可被 mesh 共享的材质资源数据。

2. 新增模型资产拆分结构。

- 新增 `AssetTypes.h`。
- `MeshAsset` 保存 CPU 侧顶点、索引、顶点属性标记和材质引用。
- `ModelNodeAsset` 保存模型节点层级和 mesh 索引。
- `ModelAsset` 保存源路径、mesh 资产、material 资产和根节点。

3. `Model` 改为资产导入器和实例化器。

- `Model::loadAsset()` 负责用 Assimp 导入模型并生成 `ModelAsset`。
- `Model::instantiate()` 负责从 `ModelAsset` 创建运行时 `GameObject / Mesh` 树。
- 运行时 `Mesh` 复制 `MeshAsset` 的几何数据并引用 `MaterialAsset`。
- 模型材质贴图继续通过 `AssetManager` 加载，支持外部贴图和 GLB embedded texture。

4. `AssetManager` 增加模型缓存。

- 新增 `loadModelAsset()`。
- 新增 `modelCache_`，按解析后的路径缓存 `ModelAsset`。
- 同一个 OBJ / FBX / GLB 路径重复加载时不会重复 Assimp 导入。

5. `Scene` 不再直接拥有 `Model*` 导入对象。

- `Scene::createModel()` 改为通过 `AssetManager::loadModelAsset()` 获取模型资产。
- `Scene` 保存 `std::shared_ptr<ModelAsset>`，用于保持资产生命周期。
- 运行时对象仍挂到 `root` 下，`renderableObjects` 仍作为当前阶段的渲染列表。

6. 新增 `MaterialSystem`。

- 新增 `Renderer/MaterialSystem.h/.cpp`。
- `MaterialSystem` 负责在渲染时把 `Material / MaterialAsset` 绑定到指定 `Shader`。
- 支持从指定 texture slot 开始绑定，避免覆盖 shadow map 等 pass 级纹理。
- 为当前旧模型 shader 保留 `baseTexture` 兼容绑定，同时设置新材质 shader 使用的 `diffuseMap / normalMap / metallicMap / roughnessMap` 等 uniform。

7. `MeshRenderer` 改为显式控制材质绑定时机。

- shadow pass 调用 `Scene::DrawObjects(depthShader)`，只设置 model matrix，不绑定材质。
- scene pass 由 `MeshRenderer` 遍历可渲染对象，根据 `MaterialAsset::shader` 选择 shader，再由 `MaterialSystem` 绑定材质，并从 slot 2 开始避开 `baseTexture`/`shadowMap` 的历史占用。

### 架构影响

新的模型渲染链路变为：

```text
Scene::createModel(path)
  -> AssetManager::loadModelAsset(path)
  -> Model::loadAsset(path)
  -> ModelAsset / MeshAsset / MaterialAsset
  -> Scene 保存 ModelAsset shared_ptr
  -> Model::instantiate(ModelAsset)
  -> GameObject / Mesh 引用 MaterialAsset
  -> MeshRenderer 选择 pass shader
  -> MeshRenderer 按 MaterialAsset::shader 选择 shader
  -> MaterialSystem 绑定材质数据
  -> Mesh::draw()
```

职责边界更清晰：

- `Material`：只描述材质数据，不知道 Shader，不直接调 GL。
- `MaterialSystem`：负责“材质数据如何绑定到当前 shader”。
- `ModelAsset / MeshAsset / MaterialAsset`：保存导入后的资源数据。
- `Model`：负责导入和从资产实例化运行时对象。
- `AssetManager`：负责资源路径解析、贴图缓存、模型缓存。
- `Scene`：负责场景对象树和资产引用，不再直接拥有导入器对象，也不参与材质绑定。
- `MeshRenderer`：负责 pass 级渲染决策，决定阴影 pass 是否跳过材质绑定。

### 验证情况

已做：

- 扫描旧 `mesh->material`、`Material::setUniform()`、`generateShader()` 调用，已清理核心旧材质绑定路径。
- `git diff --check` 通过，仅有当前仓库行尾转换警告。
- 检查 CMake：`Renderer/*.cpp` 和 `Base/*.cpp` 使用 glob，新文件会被纳入 engine target。

未完成：

- 当前环境暂未完成真实编译和运行验证。

### 后续注意

- 当前主渲染仍使用旧 `Fragmodel_lighting`，它主要识别 `baseTexture`/`shadowMap`；`MaterialSystem` 已做兼容，但完整 PBR/多贴图效果需要下一步切到统一材质 shader 或引入 shader variant。
- `Scene` 仍使用裸指针管理 `GameObject / Mesh / Light`，后续应继续迁移到 `std::unique_ptr` 或 ECS/Handle。
- `MeshAsset` 当前保存 CPU 几何数据，运行时 `Mesh` 每次实例化会重新创建 GPU buffer；后续可继续拆 `MeshAsset` 和 GPU `MeshResource`。
- 模型缓存目前按解析后路径缓存，不包含导入参数差异；以后如果导入 flags 可配置，需要把 flags 纳入 cache key。
### 追加改动：Shader 资源引用与渲染层按材质选 shader

本轮继续清理材质和 shader 的职责边界，目标是接近 Unity/中小型渲染引擎常见模型：`MaterialAsset` 可以引用 shader 资源，但不拥有具体 `Shader` 对象，也不直接执行渲染。

具体调整：

1. 新增 `ShaderHandle / ShaderLibrary`。

- 新增 `ShaderLibrary.h/.cpp`。
- `ShaderHandle` 是轻量资源引用，只保存 shader 名称。
- `ShaderLibrary` 统一创建和缓存内置 shader：`engine/default-lit`、`engine/depth-only`、`engine/light-debug`。
- `AssetManager` 持有 `ShaderLibrary`，shader 生命周期进入资源系统。

2. `MaterialAsset` 增加 shader 引用。

- `MaterialAsset` 新增 `ShaderHandle shader`。
- 默认材质使用 `engine/default-lit`。
- 这使材质可以描述“使用哪个 shader”，但不会退回到 `Material` 直接持有 `Shader` 并调用 GL 的旧结构。

3. `MeshRenderer` 改为按材质解析 shader。

- `MeshRenderer` 构造函数改为接收 `AssetManager&`。
- 默认 lit、depth、light debug shader 从 `AssetManager::getShaderLibrary()` 获取。
- 主渲染 pass 遍历 `Scene::GetRenderableObjects()`，对每个 mesh 通过 `mesh->materialAsset->shader` 找到 shader。
- 找到 shader 后由 `MeshRenderer` 设置 pass 级 uniform，由 `MaterialSystem` 绑定材质参数，最后提交 draw。

4. `Scene` 不再参与材质绑定。

- `Scene::RenderObject(...)` 改为 `Scene::DrawObjects(Shader&)`。
- `Scene` 只负责对象列表和 transform，不再 include `MaterialSystem`。
- 阴影 pass 使用 `DrawObjects(depthShader)`，主渲染 pass 由 `MeshRenderer` 自己按材质处理。

5. `Shader` 补充 GL program 生命周期释放。

- `Shader::ID` 默认初始化为 0。
- 新增 `Shader::~Shader()`，析构时调用 `glDeleteProgram`。
- 这是 shader 进入资源库托管后的必要清理。

新的主渲染路径：

```text
MeshRenderer::render(scene)
  -> scene.GetRenderableObjects()
  -> mesh->materialAsset
  -> materialAsset->shader
  -> AssetManager::ShaderLibrary::get(shaderHandle)
  -> MeshRenderer 设置相机/灯光/阴影等 pass uniform
  -> MaterialSystem 绑定材质贴图和参数
  -> Mesh::draw()
```

这次调整后的职责边界：

- `MaterialAsset`：保存 shader 引用和材质参数。
- `ShaderLibrary`：创建、缓存、管理 Shader 对象。
- `AssetManager`：统一资源入口，持有 shader library / texture cache / model cache。
- `Scene`：只关心场景对象和对象列表。
- `MeshRenderer`：负责根据 pass 和材质选择 shader，并提交 draw。
- `MaterialSystem`：负责把材质数据绑定到当前 shader。

后续建议：

- 把 `engine/default-lit` 替换成真正统一的材质 shader，消除当前 `baseTexture` 兼容逻辑。
- 引入 `ShaderPass` 或 `Technique`，让一个 shader 资产能描述 Forward / Shadow / DepthOnly / GBuffer 等多个 pass。
- 把 `GraphicsPipeline` 从临时结构升级成可缓存的 `PipelineState`，避免每个 mesh 反复拼 pipeline。
### 追加改动：删除旧 BasePassRenderer 实验 pass

本轮还清理了旧的 `BasePassRenderer`：

- 从 `Example/main.cpp` 删除旧备用入口函数和 `BasePassRenderer` 注释残留。
- 删除 `Renderer/BasePassRenderer.h/.cpp`。
- 原因：该类已经不在新 `Renderer` 主流程中使用，并且保留旧式 `TRefCountPtr<Shader>`、直接资源路径、独立 pass 组织方式，继续保留会干扰当前架构方向。
- 后续如需要 base pass，应基于 `Renderer + RenderGraph + AssetManager + MaterialSystem` 重新实现，而不是恢复旧类。
### 追加改动：运行时可见日志与关键错误输出

本轮增加运行时日志系统，解决 WIN32 子系统启动后没有控制台、shader 编译失败和资源加载失败不容易发现的问题。

具体调整：

1. 新增 `Logger`。

- 新增 `Base/Logger.h/.cpp`。
- Windows 下启动时主动 `AllocConsole()`，显示 `RenderEngine Log Console`。
- 同时写入 `logs/engine.log`。
- 提供 `Logger::Info / Warn / Error`，后续模块统一通过 Logger 输出运行时信息。

2. 应用启动阶段初始化日志。

- `WinMain` 中在 `glfwInit()` 前初始化 Logger。
- GLFW 初始化失败、窗口创建失败、GLAD 初始化失败都会输出明确错误。
- 关闭程序时调用 `Logger::Shutdown()`。

3. Shader 编译/链接错误增强。

- `Shader` 构造函数增加 debug name 参数。
- shader 编译失败时输出 shader 名称、阶段、OpenGL info log。
- 同时输出 shader 源码前 80 行预览并带行号，方便直接定位语法错误。
- `ShaderLibrary` 注册 shader 时输出 shader 名称；未知 shader 会输出 fallback warning。

4. 资源加载日志。

- `Texture2D` 贴图文件解码失败时输出路径和 stb failure reason。
- embedded texture 解码失败时输出数据大小和原因。
- `AssetManager` 输出 texture/model cache hit、首次加载、模型加载失败等信息。
- `Model` 输出 Assimp 导入失败路径和错误信息，导入成功时输出 mesh/material 数量。
- `Scene::createModel` 输出模型资产为空、实例化失败和创建成功信息。

5. 渲染关键错误日志。

- `OpenGLRenderContext::bindPipeline` 遇到 null shader 会输出错误。
- FBO 创建后检查 `glCheckFramebufferStatus`，不完整时输出 framebuffer id 和状态码。
- 启动后尽量启用 OpenGL debug callback；如果当前驱动/context 不支持，会输出 warning。
- 后处理关键 pass 中的 `glGetError()` 检查会通过 Logger 输出上下文信息。

运行后排查方式：

```text
1. 启动程序后看 RenderEngine Log Console。
2. 如果窗口闪退或控制台没保留，打开 <项目根目录>/logs/engine.log。
3. shader 编译错误优先看 "Shader compile failed"，里面会有 shader name、stage、info log、源码预览。
4. 黑屏优先看 "Framebuffer incomplete"、"bindPipeline called with null shader"、"OpenGL debug message"。
```

## 076e0e5 - 修复运行时诊断日志与 OpenGL 状态绑定问题

- 提交时间：2026-07-20 14:52:14 +0800
- 改动类型：修复 / 运行时诊断 / 渲染稳定性 / 构建验证
- 建议提交标题：`修复运行时诊断日志与 OpenGL 状态绑定问题`

### 改动摘要

本轮目标是让程序运行失败时能直接看到错误原因，并修复验证过程中暴露出的 OpenGL 状态问题。当前 Release 版本已经可以正常启动，运行日志会输出到控制台和 `logs/engine.log`。

### 具体改动

1. 修复 `RenderGraph` 前置声明命名空间不一致。

- `RenderGraph` 当前是全局类，`Scene.h` 之前把它声明在 `realtimerenderingengine` 命名空间内，导致 `Scene`、`MeshRenderer` 使用到的类型不一致。
- 调整后 `Scene` 与渲染 pass 使用同一个 `::RenderGraph` 类型，避免编译期签名不匹配。

2. 重写 `OpenGLRenderContext::beginRendering(FrameBufferInfo&)` 的 FBO 创建逻辑。

- 清理原先损坏的括号和乱码注释区域，避免语法级联错误。
- 创建 framebuffer 后立即检查 `glCheckFramebufferStatus`。
- color attachment 为空时输出明确错误。
- depth / depth-stencil / cubemap depth attachment 的绑定路径统一处理。

3. 修复 pipeline 绑定时没有激活 shader 的问题。

- `OpenGLRenderContext::bindPipeline()` 现在会调用 `pipeline.shader->use()`。
- 原问题会导致后续 uniform 写入落到上一个仍处于 active 状态的 program 上，运行时表现为 OpenGL 报 `Uniform must be a matrix type in call to UniformMatrix*` 或渲染结果异常。
- 这是典型 OpenGL 状态机问题：`GraphicsPipeline` 绑定不完整时，材质和 pass 的 uniform 设置无法保证作用到目标 shader。

4. 修复贴图采样参数导致的 `GL_INVALID_ENUM`。

- `GL_TEXTURE_MAG_FILTER` 只能使用 `GL_LINEAR` 或 `GL_NEAREST`，不能使用 mipmap filter。
- 2D texture 不再设置 `GL_TEXTURE_WRAP_R`。
- mipmap 生成条件从只判断 `Linear` 调整为只要不是 `MipmapMode::None` 就生成。

5. 补齐编译稳定性修复。

- `MaterialAsset`、`ModelAsset` 的前置声明从 `class` 改为 `struct`，与真实定义一致。
- `PostProcessRenderer.h` 引入完整 `Shader` 类型，避免 `TRefCountPtr<Shader>` 析构时类型不完整。
- `main.cpp` 引入 `Shader.h`，并显式使用 `std::to_string`。
- `getBlendFactor()` 增加兜底返回值，避免控制流缺少返回值。
- 后处理 shader 参数字面量改为 `float`，消除类型警告。

6. 修复 Assimp 运行时 DLL 需要手动复制的问题。

- `Example/CMakeLists.txt` 增加 `ASSIMP_RUNTIME_DLL` 变量，集中记录 `assimp-vc142-mt.dll` 路径。
- 保留 `example` 的 `POST_BUILD copy_if_different`，确保 `example.exe` 链接完成后把 Assimp DLL 复制到 `$<TARGET_FILE_DIR:example>`。
- 新增 `copy_example_runtime_dlls` 目标并加入 `ALL`，即使 `example` 本身被判断为 up-to-date，构建 solution 时也会检查并补齐运行时 DLL。
- 原因：Windows 运行 exe 时默认不会去第三方库目录找 DLL，动态库必须位于 exe 同目录、系统目录或 PATH 中；只链接 `.lib` 不能自动解决运行时 DLL 部署。

7. 忽略运行产物。

- `.gitignore` 增加 `logs/` 和 `imgui.ini`。
- 原因：这些文件由本地运行生成，不属于源码提交内容；如果一次性暂存未暂存文件，容易把本机日志和 UI 状态提交进去。

### 验证情况

- `cmake --build build --config Debug`：通过。
- `cmake --build build --config Release`：通过。
- `build/src/Example/Release/example.exe`：正常启动，8 秒启动检查期间进程保持运行。
- `logs/engine.log`：成功生成，当前启动日志未出现 shader 编译失败、framebuffer incomplete 或高优先级 OpenGL 错误。

### 后续注意

- Debug exe 直接双击如果退出码为 `0xC0000135`，原因通常是缺少 Visual Studio Debug CRT DLL，并不是引擎主逻辑已经进入后崩溃；用 Visual Studio F5、Developer Command Prompt、补齐 Debug CRT PATH，或直接运行 Release。
- 后续如果继续往中小型渲染引擎方向推进，建议把当前日志继续扩展成 `Logger + Assert + GL_CHECK` 的统一诊断层，而不是在各模块零散调用 `glGetError()`。

## 699616f - 添加 Mesh AABB 拾取基础接口

- 提交时间：2026-08-22 21:11:41 +0800

- 改动类型：场景基础能力 / 编辑器支撑
- 建议提交标题：`feat(scene): 添加 Mesh AABB 拾取基础接口`

### 改动摘要

- `Scene::pickObject` 将屏幕像素转换为世界空间射线，并与可渲染对象下每个 Mesh 的世界空间 AABB 相交。
- 返回距离相机最近的 `GameObject`，并可通过输出参数返回准确命中的 `Mesh`。
- 第一版采用 CPU Bounds 拾取，不增加 GPU ID Pass，也不改变渲染流程；后续编辑器层负责调用此接口并展示选择状态。

### 验证

- `git diff --check` 通过。
- 后续编辑器层接入完成后，Release 构建与启动验证通过；完整验证记录见 `e4b16c5` 条目。

## 30f41f4 - 增加场景层级与对象网格选择

- 提交时间：2026-08-22 21:20:36 +0800

- 改动类型：编辑器功能 / 场景交互
- 建议提交标题：`feat(editor): 增加场景层级与对象网格选择`

### 改动摘要

- EditorUI 接入 `Scene::pickObject`：点击未被 ImGui 控件占用的场景区域时，更新当前选择的对象和具体 Mesh。
- Scene Hierarchy 递归展示导入对象的真实节点树，不再仅显示根节点的第一层子对象。
- 节点选择与 Mesh 选择分离：节点将作为后续 Transform 操作目标，Mesh 将作为 Material Inspector 的精确目标。
- 选中信息面板显示对象、Mesh 与材质名称。

### 文档

- 新增 `EDITOR_SELECTION.md`，记录拾取流程、递归层级与节点/网格选择语义。

## 7687ccb - 增加右键自由相机控制

- 提交时间：2026-08-22 21:30:40 +0800

- 改动类型：编辑器输入 / 相机控制
- 建议提交标题：`feat(editor): 增加右键自由相机控制`

### 改动摘要

- 编辑器启动时保持鼠标可见，避免默认锁定鼠标影响 ImGui 操作与场景拾取。
- 仅在按住右键且 ImGui 未接管鼠标时锁定光标，进入相机观察模式。
- 相机观察模式中，WASDQE 控制前后左右上下移动，鼠标控制视角；松开右键立即恢复编辑器鼠标。
- 切换观察模式时重置首帧鼠标状态，避免光标锁定或释放时产生视角突跳。
- 滚轮在 ImGui 未接管鼠标时调整相机 FOV。

### 文档

- 新增 `EDITOR_CAMERA_CONTROL.md`，记录编辑器相机输入约定。

## e4b16c5 - 增加 Transform Gizmo、选中边框与相机输入隔离

- 提交时间：2026-08-24 09:01:23 +0800

- 改动类型：编辑器交互 / 调试可视化 / 输入修复
- 建议提交标题：`feat(editor): 增加 Transform Gizmo、选中边框与相机输入隔离`

### 改动摘要

- 增加世界坐标系 Move、Rotate、Scale Gizmo：移动轴使用箭头，缩放轴使用方块，中心方块支持等比缩放。
- 旋转 Gizmo 使用各旋转平面的三维圆环；拖动时采用鼠标射线与旋转平面求交，并通过有符号夹角计算旋转增量，避免因视角变化造成方向反转。
- 选中节点显示其子树 Bounds，选中 Mesh 时只显示该网格 Bounds；当前以 ImGui 前景线框绘制，后续可升级为深度感知 Outline Pass。
- Q/W/E/R 分别切换 Select、Move、Rotate、Scale；右键相机观察时禁用这些快捷键，确保 WASDQE 完全交给相机。

### 文档

- 新增 `TRANSFORM_GIZMO.md`，记录 Gizmo 操作、边框行为及旋转算法。

## 未提交 - 完善开发工作流并修正架构说明

- 改动类型：工程流程 / 文档治理
- 建议提交标题：`docs: 完善开发工作流并修正架构说明`

### 改动摘要

- 新增仓库根目录 `AGENTS.md`，定义架构优先、根因定位、职责边界和避免临时补丁的实现原则。
- 按任务类型建立最短调查链路，避免无关的全仓扫描、重复文档阅读和构建调用。
- 以风险分级验证替代一刀切构建，明确不同改动的最低验证证据。
- 明确 Changelog、专题文档、架构文档与提交范围的同步规则，并区分当前实现与规划能力。
- 增加多 Agent 协作、外部输入不可信和第三方依赖治理规则。
- 规定最终交付必须说明验证结果与未覆盖风险。
- 修正 RenderGraph 已支持资源读写声明和稳定拓扑排序、但仍缺少资源句柄和资源池的架构事实。

## 修正 Git UTF-8 暂存编码规则

- 改动类型：构建维护 / 编码修复
- 建议提交标题：`fix: 修正 Git UTF-8 暂存编码规则`

### 改动摘要

- 移除 `.gitattributes` 中对 UTF-8 源码和文档设置的 `working-tree-encoding=UTF-8`。
- 原规则会使 Windows Git 在暂存时重复加入 UTF-8 BOM，导致同一文件多次提交后出现不可见文件头累加。
- 保留统一文本与 CRLF 工作区规则；源码编译编码继续由 CMake 的 MSVC `/utf-8` 选项保证。

### 验证

- `git check-attr -a` 确认源码和文档不再声明 `working-tree-encoding`。
- `git diff --check` 通过。

## 引入 RenderGraph 资源句柄与 RenderTargetPool

- 改动类型：渲染架构 / RenderGraph / GPU 资源生命周期
- 建议提交标题：`feat(rendergraph): 引入资源句柄与 RenderTargetPool`

### 动机与根因

- 旧 RenderGraph 只用字符串和可选指针排序 Pass；HDR 与后处理目标由各 Renderer 私自长期持有，Graph 不知道资源身份、生命周期和可复用性。
- 这会让后续 SSAO、TAA、Outline 等临时目标继续在各模块扩散，无法统一统计、复用或验证资源依赖。

### 关键实现

- 新增 `RenderGraphResourceHandle`、外部资源导入和 transient RenderTarget 创建接口；同一外部 identity 会去重为同一 Graph 资源。
- 新增 Renderer 持有的 `RenderTargetPool`，按尺寸、附件格式与采样器匹配缓存目标；Graph 只在编译时借用、在销毁/clear 时归还。
- 资源访问可直接引用 Handle；Graph 记录资源数量、导入/临时数量和本帧临时分配数。
- Shadow、Scene HDR 和 Bloom 迁移到句柄依赖：Bloom 合成输出已成为实际 Pool transient 目标，后处理 screen pass 只保存非拥有视图。
- EditorUI RenderGraph 面板增加资源与池复用统计。

### 验证

- `cmake -S . -B build` 与 `cmake --build build --config Release` 通过。
- 默认 Release `example.exe` 运行 8 秒仍保持存活；日志未出现新的 Shader 编译失败、Framebuffer 不完整或 `[ERROR]`。仍有既有 OpenGL `MEDIUM` shader recompilation 性能警告。

### 限制与后续

- 当前仅 Bloom 合成输出使用 transient Pool；其余 Bloom mip、Radial/Motion/Cartoon/Ripple 目标仍是 PostProcessRenderer 长期目标，需在下一切片迁移。
- 资源别名、texture/buffer 子资源、GPU barrier 和跨队列调度尚未实现。

## 迁移后处理临时目标至 RenderTargetPool

- 改动类型：后处理重构 / GPU 资源生命周期
- 建议提交标题：`refactor(postprocess): 迁移后处理临时目标至 RenderTargetPool`

### 动机与根因

- 首期 Pool 只迁移了 Bloom 合成结果；高光提取、Bloom mip 和无状态后处理仍由 `PostProcessRenderer` 长期持有，资源生命周期仍不符合“单帧 Graph 管理、跨帧 Pool 复用”的边界。
- Motion Blur 的 A/B 纹理与其不同：它们会读取上一帧输出，若随 Graph 归还，历史语义和结果都会被破坏。

### 关键实现

- Bloom high-light、五级 downsample/upsample、Radial、Cartoon 和 Ripple 输出均改为 Graph transient RenderTarget。
- 后处理 Pass 通过 Handle 查询目标，输出只在本帧结束后以非拥有指针提供给 tone mapping screen pass。
- 删除无状态目标的构造与 resize 逻辑；窗口 resize 不再逐个重分配它们，Pool 会根据新描述惰性分配兼容目标。
- Motion Blur A/B 保持 `PostProcessRenderer` 持久所有权，并继续在 resize 时重置历史状态。

### 验证

- `cmake --build build --config Release` 通过。
- 临时以 Radial（含 Bloom）和 Motion Blur 作为默认效果分别启动 Release `example.exe` 8 秒，进程保持存活；日志确认 Pool 为 Bloom 链和 Radial 分配资源，未出现新的 Shader 编译失败、Framebuffer 不完整、Graph 循环或 `[ERROR]`。

### 限制与后续

- 当前 Graph 仍将整条 Bloom mip 链作为单个 Bloom Pass 内部步骤执行，尚未拆成独立 Pass，因此不能对单个 mip 做生命周期别名。
- 下一阶段应补充资源别名/生命周期区间分析，或将 Bloom 子步骤拆为细粒度 Pass；不要把 Motion 的 temporal history 混入 transient Pool。

## 引入材质实例覆盖与 Mesh Inspector

- 改动类型：材质系统 / 编辑器功能 / 渲染数据流
- 建议提交标题：`feat(material): 引入材质实例覆盖与 Mesh Inspector`

### 动机与根因

- 先前 Inspector 缺少按 Mesh 编辑材质参数的能力；若直接修改 `MaterialAsset`，会污染引用同一导入材质的其他模型实例。
- 材质参数的覆盖归属场景 Mesh，渲染器需要取得该 Mesh 的最终材质，而不能只读取共享资产。

### 关键实现

- 新增按需创建的 `MaterialInstance`；它保留基础 `MaterialAsset` 引用，并在首次编辑时复制基础参数。
- `Mesh` 提供最终材质解析、创建实例覆盖和重置为基础资产的接口。
- `RenderQueueBuilder` 将实例覆盖快照提交至 `RenderItem`，透明队列判定使用最终 opacity；`RenderQueue` 将不同实例视作不同材质状态。
- `MaterialSystem` 优先绑定实例参数，未覆盖时继续绑定共享 `MaterialAsset`；`MeshRenderer` 不直接处理覆盖细节。
- Mesh Inspector 可编辑 Base Color、Emissive、Metallic、Roughness 和 Opacity，并提供 `Reset Material to Asset`。
- 新增 `docs/MATERIAL_INSTANCES.md`，说明数据流、限制与后续贴图覆盖/序列化规划。

### 验证

- `cmake --build build --config Release` 通过。
- Release `example` 后台运行 8 秒保持正常；日志未出现新的 Shader 编译失败、Framebuffer 不完整或高优先级 OpenGL 错误。
- 仍需人工验证：加载同一模型两次，编辑一个实例的具体 Mesh 材质，确认另一个实例不变，并确认重置按钮恢复基础材质。
