# Render Engine 架构与实现说明

## 1. 项目定位

项目包含可独立链接的实时渲染引擎 Engine，以及由 Example 和 Editor 组成的模型查看器。Viewer 提供窗口、输入、默认展示场景和帧呈现，OpenGL Viewer 还提供编辑交互。宿主链接 `engine` 和所选后端目标（`engine_opengl` 或 `engine_vulkan`），自行提供相机和窗口，并可使用 Scene 或直接提交渲染数据。GPU 资源、Renderer、场景资源与 AssetManager 需要先于上下文释放。OpenGL 宿主在资源创建、使用及销毁时绑定对应上下文。Vulkan 宿主在 `beginFrame()` 和 `present()` 之间提交帧。仅构建引擎可配置 `-DBUILD_VIEWER=OFF -DBUILD_TESTING=OFF`。

技术栈包括 C++、OpenGL、Vulkan、GLFW/GLAD、Assimp、GLM、ImGui 和 CMake。

## 2. 当前实现与分层

```text
Viewer
  ├─ Example：GLFW 窗口与输入、FlyCameraController、默认场景和窗口呈现
  └─ Editor：模型选择与导入、Inspector、Gizmo、曝光、抗锯齿和后处理设置

Renderer
  ├─ MeshRenderer：拥有方向光阴影目标、计算光空间矩阵，调度 PBR、灯光调试和 IBL
  ├─ PostProcessRenderer：Bloom 与其他 HDR 后处理
  ├─ DisplayRenderer：曝光映射到线性显示颜色，按设置执行 FXAA
  ├─ RenderGraph：校验资源访问并按依赖稳定排序后执行当前帧 Pass
  ├─ RenderQueueBuilder：从 RenderFrameInput 构建 RenderItem，执行视锥裁剪与分类
  ├─ RenderQueue：保存 shadow / opaque / transparent 队列并完成排序
  ├─ RenderTarget：拥有 framebuffer attachment 和尺寸
  └─ MaterialSystem：把材质数据绑定到 Shader

Scene（可选）
  ├─ SceneNode 层级树、局部可见性和 Transform，节点持有 Mesh 实例
  ├─ Light、阴影配置、可选 HDR 路径与拾取
  └─ ModelAsset 实例化与 Scene 到 RenderFrameInput 的适配

Assets
  ├─ ModelImporter：Assimp 模型解析、贴图依赖与自持有的 CPU 产物
  ├─ AssetManager：路径解析、设备上传与缓存发布
  └─ MeshResource、MaterialAsset、ShaderLibrary

RHI
  ├─ Geometry、Texture2D 和 Shader 描述跨后端资源，RenderContext 负责创建、绘制和绑定
  ├─ OpenGLRenderContext 管理 VAO、原生纹理、程序与 FBO
  └─ VulkanRenderContext 管理设备、动态渲染、同步与帧资源，Vulkan 呈现由宿主调度
```

职责原则：

- `Scene` 回答“世界里有什么”，不决定用哪个 pass 渲染。
- `Renderer` 回答“这一帧如何渲染”，不拥有场景业务对象。
- `AssetManager` 负责资源定位、加载与复用。
- `MaterialAsset` 描述 Shader 引用和参数，不直接调用 OpenGL。
- `MaterialSystem` 把材质映射为 uniform 与 texture slot。
- `RenderTarget` 负责 attachment 所有权、Framebuffer 描述和 resize。
- `RenderContext` 以显式注入的方式提供 GPU 资源创建和渲染命令。Base 的 Camera 和 Light 保存 CPU 数据，Scene 的 Transform 与 Mesh 实例保存变换和资源引用。AssetManager 和 ShaderLibrary 通过 RHI 创建资源。
- `RenderContext::bindPassTexture2D()` 在已开始的阶段临时绑定二维采样纹理，`endRendering()` 恢复该槽位在首次临时绑定前的值。调用方预先准备纹理采样状态。场景颜色复制和 SSAO 使用此接口，使后续自定义材质继续采样宿主绑定的纹理。
- 当前 `RenderContext::deviceInfo()` 返回设备诊断信息的值拷贝。OpenGL 调用方应先在当前线程激活目标上下文并加载 GL 入口，查询从该上下文读取设备名、API 主次版本和实现版本字符串。Vulkan 从已选物理设备读取设备名、设备支持的 API 主次版本与驱动描述，实例请求的版本由初始化流程决定。未实现查询的后端以及尚未创建逻辑设备的 Vulkan 上下文返回空值。
- 同一快照的 `maxTexture2DDimension` 表示二维纹理最大边长（纹素），`maxSimultaneousColorOutputs` 取颜色附件数上限与可同时写入的片元颜色输出数上限的较小值，字段为零表示该后端未报告。这两个设备上限用于诊断。创建具体资源时仍需满足格式、用途、样本数及后端实现约束。
- 快照的可选字段 `computeWorkGroups` 报告单次 dispatch 每轴的组数上限、每组每轴的局部尺寸上限，以及每组调用总数上限。OpenGL 4.3 起从核心能力查询，较低版本在当前上下文公布 `GL_ARB_compute_shader` 时查询，否则保留空值。Vulkan 报告已选物理设备的属性。实际调度通过 `computeCapabilities()` 检查上下文、队列和资源上限。OpenGL Viewer 优先请求 4.3，失败后用 4.2 尝试创建图形上下文。Vulkan 在第一个可呈现的图形设备上优先选择支持计算的同一队列。

OpenGL 与 Vulkan Compute 支持 SSBO、单采样二维和三维 storage image，以及单采样的普通 `sampler2D`。RHI 托管资源与独立计算管线。每次调度提供管线声明的全部资源，按字节范围和偏移对齐核对缓冲区，按维度、格式和 mip 核对存储图像，并检查各轴工作组数及资源所属上下文。OpenGL 反射核对资源类型及绑定，读写权限和图像格式由调用方与 GLSL 一致地声明。Vulkan 用 shaderc 编译 Compute 阶段，从 SPIR-V 核对图像维度、格式与读写修饰，保留集合 0 内的绑定编号，在创建模块前核对能力和扩展声明。计算管线使用独立的布局和绑定点。每次派发使用单独的描述符集，在帧 fence 完成后随描述符池回收。

调度与资源屏障在图形阶段之外执行。RenderGraph 可根据区段的实际前后访问准备缓冲区屏障，独立调用 RHI 时由调用方声明。OpenGL 按消费者选择 shader storage 或 buffer update 屏障。Vulkan 以声明的字节范围和访问范围录制同步屏障，使用可见且一致的宿主内存实现当前 SSBO 分配。`Readback` 允许提交后等待帧 fence 并拷贝到调用方内存。 [OpenGL 4.3 核心规范](https://registry.khronos.org/OpenGL/specs/gl/glspec43.core.pdf) · [Vulkan 同步示例](https://docs.vulkan.org/guide/latest/synchronization_examples.html)

可写图像使用 `TextureUsage::Storage`，当前格式范围为后端探测通过的 RGBA8 UNorm、RGBA16F、RGBA32F。OpenGL 在具有核心 image 查询能力的路径上分别检查 load 和 store，并按消费者选择 image access 或 texture fetch 屏障。Vulkan 在 GENERAL 中按 mip 保存存储访问类型，两次访问之间有写入时，即使布局相同也记录屏障。纯 Storage 图像经上传并生成 mip 后转入 GENERAL。可采样输出在图形或计算采样前切换为可采样布局。 [OpenGL 内部格式查询](https://registry.khronos.org/OpenGL/specs/gl/glspec43.core.pdf#page=520) · [Vulkan 存储图像](https://docs.vulkan.org/guide/latest/storage_image_and_texel_buffers.html)

Compute 读取二维颜色或深度时，RenderGraph 使用原有 `ShaderSample` 声明建立同队列的生产与消费关系。派发绑定整张采样纹理，所有 mip 均须处于可采样状态，采样和存储槽不得引用同一张纹理。采样采用纹理描述的过滤与寻址。OpenGL 还原宿主的二维纹理、显式采样器和活动槽，Vulkan 在 Compute 绑定点使用组合图像采样描述符，按原生纹理格式检查线性过滤能力。关闭 mipmap 时仍区分缩小和放大过滤，采样始终取基础级。 [OpenGL 采样器状态](https://registry.khronos.org/OpenGL/specs/gl/glspec46.core.pdf#page=603) · [Vulkan 资源描述符](https://docs.vulkan.org/spec/latest/chapters/descriptors.html) · [Vulkan 采样过滤映射](https://docs.vulkan.org/refpages/latest/refpages/source/VkSamplerCreateInfo.html)

`TextureKind::ThreeD` 通过 `TextureDesc::depth` 指定 Z 体素数，mip 逐轴缩小。Z 坐标属于 mip 内部，帧图与 RHI 将整个 mip 作为数组层 0 的一个子资源。`ComputeStorageImageSlot::kind` 区分 `image2D` 与 `image3D`。OpenGL 在 3D 目标探测格式并绑定该 mip 的完整层集，Vulkan 创建一个数组层的 `VK_IMAGE_TYPE_3D`，为各存储 mip 建立 `VK_IMAGE_VIEW_TYPE_3D`。当前由 GPU 填充体素，显式写入所需各 mip，3D 纹理旁路二维上传、自动生成 mip 和帧缓冲附件入口。 [OpenGL 整 mip 绑定](https://registry.khronos.org/OpenGL/specs/gl/glspec46.core.pdf#page=312) · [Vulkan 图像创建](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageCreateInfo.html) · [Vulkan 图像视图](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageViewCreateInfo.html)

图形 `sampler3D` 在两个后端的反射布局中都报告三维维度，按可用浮点与 UNorm 格式支持浮点采样值。带 `Sampled` 用途的图像完成所需各 mip 的写入后，帧图按完整视图切换到采样状态。`bindPassTexture3D` 在阶段内临时绑定，结束阶段时归还宿主槽。两个后端分别保存二维和三维目标，提前归还同槽的二维输入时仍保留本阶段的三维输入。未提供三维输入时，Vulkan 图形绘制按缺少所需资源处理。

帧图和直接 RHI 状态转换共用纹理用途检查，例如纯 Storage 资源在采样或颜色附件请求时会被拒绝。用途不匹配时保留原生状态，调用方可继续按原用途访问。Vulkan 的 Present 状态限于当前获取的交换链图像。 [Vulkan 图像屏障](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageMemoryBarrier2.html)

同一缓冲区可声明 `Storage | Indirect`。图形阶段开始前将命令区段转换为 `IndirectRead`，Vulkan 以 DRAW_INDIRECT 和 INDIRECT_COMMAND_READ 同步，OpenGL 以 `GL_COMMAND_BARRIER_BIT` 同步。`drawIndirect` 在图形阶段从四字节对齐的偏移读取一条 `DrawIndirectCommand`。生成方负责有效的顶点范围与实例数，`firstInstance` 固定为零以兼容两个后端。 [OpenGL command 屏障](https://wikis.khronos.org/opengl/GLAPI/glMemoryBarrier) · [Vulkan 管线同步与访问范围](https://docs.vulkan.org/spec/latest/chapters/synchronization.html)

`LuminanceMeter` 为视图的 HDR 输入安排测光阶段。默认 Compute 路径接收支持存储读取的 RGBA32F 视图，场景测光可显式选用单采样线性 HDR 的 `sampler2D` 输入。两者共用 32 桶的局部直方图和合并归约。归约按输入的分位范围切去暗端和亮端，按桶中心和保留样本数加权，默认保留全部样本。CPU 由纹理尺寸算出整数样本区间和两端的部分权重，GPU 与实际桶计数求交。不具备 Compute 时逐级光栅降采样测全帧，每级携带亮度总和与有效计数，覆盖奇数边缘。两条路径发布一个 RGBA32F 像素，依次为 `log2` 亮度均值、原始像素数量、瞬时曝光与有效标志。Renderer 从线性场景 HDR 安排测光，位置在 Bloom、显示曲线和宿主 HUD 之前。每个视图持有两张 1×1 GPU 曝光纹理，按实际秒差在 log2 曝光域内用不同的增减时间常数逼近目标。新视图、切镜和上一帧不完整时重新采集。目标倍率受 EV 范围约束。DisplayRenderer 仅在能够实际绑定本帧曝光状态时选用自动程序，阶段结束归还宿主采样槽。曝光诊断跟随本帧选中的显示候选。时域诊断成功时使用专用显示路径，常规色调映射作为回退候选。帧的曝光枚举报告显示是否读取 GPU 状态及其测光方式，GPU 状态的 R 是实际倍率，A 表示本次测光是否有效。无效测光由适应阶段把手动倍率写入 R，色调映射直接使用该倍率。有效自动倍率遵循配置的 EV；手动倍率保留原有下限。光栅均值沿用同一适应和应用阶段。

`ShaderLibrary` 用 `ComputeShaderPassDesc` 登记计算源码与资源绑定，通过 `getComputePass` 按名称与宏集合取出 RHI 管线。计算阶段共用库的根目录、宏注入和文件热重载。成功重载后新查询获得新管线，已借出的不可变快照由调用方持有到本次使用完成。文件读取或编译失败时保留最近一次成功的变体，修复文件或触发手动刷新后可重新编译。计算与图形阶段各自调用对应的 RHI 创建接口。

`RenderContext::createFrameGpuTimer()` 在时间戳可用时返回渲染线程持有的可选计时器。每个计时器最多保留四个待取的区间，调用方在渲染阶段外标记起止，可丢弃某次区间。`poll()` 按提交顺序取出已完成的毫秒时长和调用方标签。槽位用尽时跳过一次计时，GPU 尚未完成时留待稍后取样。

只读片元存储缓冲由 `maxFragmentStorageBuffers()` 报告。RenderGraph 在绘制前将声明的字节范围转为 `FragmentStorageRead`。图形阶段通过 `bindFragmentStorageBuffers()` 给 GLSL `readonly buffer` 提供原始槽位和字节区间，反射布局提供各槽最小长度。Vulkan 从 Compute 写入同步到片元读取，把缓冲、偏移和长度纳入不可变的描述符键。创建模块前校验片元存储程序的 SPIR-V 能力和各阶段描述符总量，创建管线时核计实际颜色附件。OpenGL 调用方保证 GLSL 使用只读限定，后端在图形阶段结束时恢复宿主存储槽。无片元存储能力的后端仍可使用固定图形输入。[Vulkan 设备上限](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceLimits.html)

- OpenGL 在结束时间戳可用时读取这对结果。起始查询与结束查询同类型且先提交，此时已完成。支持查询缓冲区的上下文暂时解除宿主绑定，使结果写入 CPU 内存，在取样后恢复绑定。 [OpenGL 核心规范](https://registry.khronos.org/OpenGL/specs/gl/glspec46.core.pdf#page=71)
- Vulkan 根据提交凭据、现有帧 fence 和非阻塞查询读取已完成的区间。复用查询槽时先确认该批次完成，以免读到重置命令前的旧值。池按现有 fence 退休流程回收。 [Vulkan 查询结果规范](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetQueryPoolResults.html)
- `Camera` 提供姿态、投影和拾取视图。`CameraView::cameraId` 标识产生该视图的相机，在进程内有效。构造（包括复制和移动构造）生成新身份，赋值保留目标相机身份。Renderer 用它判定运动模糊历史是否属于当前相机，同一地址上重建相机会从当前帧重新累积。飞行控制器在 Example 中处理移动速度、鼠标灵敏度、俯仰和缩放约束。OpenGL 工作台在 ImGui 合并事件后先由 `ViewerWindowInput::route` 仲裁输入，再由 `sample` 消费相机分量。独立相机入口保留 `routeCameraInput`。右键在有效视口内按下并由飞行控制器捕获后，旋转和移动共用同一手势。被动键盘导航焦点不拦截移动。文字编辑、活动控件、左键拖动、弹窗、窗口失焦和失效视口阻止捕获，解除后须重新按右键。切换到 GLFW 捕获模式后立即读取虚拟游标位置作为基准，随后每帧在事件轮询结束后更新。右键释放回调在恢复普通游标前结算末段位移，OpenGL 工作台保留飞行对释放帧的按键归属，直到 ImGui 合并这次释放。窗口失焦时取消捕获。
- 工作台的 `WorkbenchText` 在 Editor 层按当前字体提供中文标签、状态和预设对象显示名。自定义名称、导入文件名、持久槽键及布局内的面板标识保持原值。Viewer 的交互回放使用相同的控件标签。文件选择器通过构建时配置接入翻译。界面用法见[工作台操作指南](WORKBENCH_GUIDE.md)。
- 方向光在 Scene 内保存方向与阴影配置。Renderer 将未抖动的相机视图交给 MeshRenderer，默认以相机近端至 `maxDistance` 的视锥切片拟合单个正交投影。包围球固定投影宽高，灯空间中心按各轴阴影纹素对齐。MeshRenderer 复用阴影目标，并把同一光空间矩阵传给 Shadow 和 Forward Pass。设置 `fitCamera = false` 时用原有 `extent`、`nearPlane` 和 `farPlane` 的固定投影。
- 拟合模式支持 `cascadeCount = 3` 或 `4`。通过 `splitLambda` 混合线性和对数分割，相邻层通过 `cascadeBlendFraction` 保留重叠的接收距离。MeshRenderer 为 2×2 深度图集调度有变化的瓦片，默认前向技术按视距选层并混合交界样本。渲染级联时仍维护单区图，供旧技术和图集阶段失效时使用。
- 方向光单区、级联和局部灯各自持有一份 `ShadowTileCache`。缓存按二维瓦片尺寸、列数、深度程序版次与提交凭据验证，再按光空间矩阵及视锥内投射体的顺序、网格版本与范围、变换、绕序、遮罩与形变输入比对。命中直接读取已有深度，只有失效瓦片建立新快照。未知程序和可写遮罩不复用。
- 全更新先清空旧记录与整张图，局部更新载入未改区域并清空待写瓦片。表面和体积雾仅在整张复用时允许读取已初始化的导入内容，有任一重画任务都要求本帧写入成功。部分失败清空缓存，防止采样不完整的图集。阴影队列项统计仍包含缓存命中的投射体，绘制计数只包含实际重绘。
- 方向光的滤波档位决定单点、3×3 或 5×5 PCF。拟合为核半径与投影中心取整预留空间。接收端将正交投影较粗一轴的世界纹素换算成归一化比较深度，对基础和受限斜率偏置做缩放。各点使用实际读取的纹素中心计算接收深度，越过投影深度的采样计为无遮挡。深度绘制只用光栅常量偏移补偿量化误差。
- 聚光灯由 Scene 持有位置、方向、锥半角与原有衰减参数，也可由宿主在 `RenderFrameInput::spotLights` 提交。MeshRenderer 将外半角和光照距离映射到透视阴影视锥，用专用的局部光图集承载各灯的深度。图集瓦片由 `RenderFrameOptions::localShadows` 和设备上限约束。超过瓦片预算的灯仍提供照明。
- 点光由 `PointLight::castShadows` 选择是否投影。局部图集依次分配聚光和点光，每个点光的六个面作为一个预算单元。前向光照按光源到接收点的主轴选择投影，各面在常规 90° 角度外为 PCF 保留边缘纹素。
- MeshRenderer 按瓦片保存光源投影、进入该光视锥的网格、世界变换和深度材质参数。形变网格还保存当前关节调色板与 morph 权重。图集内容来自已提交命令时可以复用，动态可写遮罩所在瓦片每帧更新。局部写入只清除待更新的瓦片。全部复用的图集通过 RenderGraph 的可选已初始化导入采样，写入计划有变化时则要求本帧写完才发布。失败帧继续照明并丢弃缓存记录。
- Shader 的程序代际在实际成功替换后递增。ShaderLibrary 在发布深度程序时核对编译源码的指纹，只为已核验输入范围的静态和形变深度程序记录缓存资格。形变投影物额外核对程序对象和代际。文件内容变化或宿主直接替换程序后，受影响的瓦片每帧重绘。加载已核验的源码后重新建立缓存。

## 3. 每帧渲染流程

```text
Viewer
  -> 收集输入，提供 RenderFrameOptions
  -> Renderer::renderFrame(scene, camera, options)
      -> extractRenderFrameInput(Scene&) 一次遍历更新全部世界矩阵并收集可见节点，再提取姿态和渲染输入
  -> Renderer::renderFrame(input, camera, options) 的共用渲染流程
      -> 构建 RenderQueue
      -> 解析输入的 HDR 路径，按需准备 IBL
      -> Shadow Pass：方向光 depth-only shadow map
      -> Scene Pass：HDR 场景颜色、深度与材质 Bloom Mask
      -> Light Debug Pass [可选]：读场景深度，叠加到场景颜色
      -> Scene Resolve [启用 MSAA 时]：输出单采样 HDR 与 Bloom Mask
      -> Post Process [可选]
          -> bloom downsample mip chain（第一层读取单采样自发光遮罩，或从场景 HDR 提取高亮）
          -> bloom upsample chain
          -> bloom composite
          -> radial / afterimage / cartoon / ripple
      -> Display [可选]：Tone Mapping → FXAA [可选]
      -> RenderGraph::execute()，返回线性 HDR 与可选的线性显示颜色
  -> screen quad 执行目标格式所需的显示编码
  -> ImGui -> swap buffers
```

HDR 返回值与 Tone Mapping 使用同一候选顺序，优先选择成功写入的所选效果，其次是 Bloom，最后是场景颜色。其他 HDR 效果优先消费同帧 Bloom，并可在 Bloom 关闭或链路未写入时消费场景 HDR。场景 Pass 未写入时返回空帧。灯光调试默认关闭，开启时使用共享场景颜色和深度的独立 framebuffer 及独立管线，保留附件内容并关闭深度写入。

`RenderFrameOptions::bloom.enabled` 独立控制材质自发光 Bloom，`bloom.intensity` 控制线性 HDR 合成强度。强度为零、负数或非有限值时跳过 Bloom 链。省略开关时保留旧效果预设，`None` 关闭 Bloom，其余预设默认启用 Bloom。两个 Viewer 默认关闭 Bloom，并共用一个明确带 HDR 自发光的样例。普通场景光照、IBL 和调试灯标记仍只影响场景颜色。场景 HDR、自发光遮罩和后处理纹理使用 `ClampToEdge`，让屏幕边缘在启用 Bloom 和回退时表现一致。

Renderer 在执行前通过 `RenderGraph::exportTexture` 分别登记 HDR 与显示输出的有序候选。整张图执行完毕后，每组发布优先级最高且本次完整写出的纹理。再次执行先撤下上次结果；清图归还借用的目标，旧导出句柄随帧失效。

`Renderer` 使用 `executeForOutputs`。图先校验整图并排序，再从所有导出候选和标记为 SideEffect 的阶段反向保留所需写入，按 mip 与层区分访问。可选采样和可能在后续覆盖写跳过时提供内容的旧写入都保留。Afterimage 更新跨帧历史，显式登记为副作用。裁剪的阶段计入 `culledPassCount`，首次使用整组瞬态 framebuffer 时借池，最后一次声明访问结束后归还。任一槽是导出候选时，整组保留至下一次输出执行、清图或析构。供直接调用者使用的 `execute` 继续执行整图。

每项成功保留的写入记录其 Pass 句柄，粒度为 mip 与层。读取或加载可指定生产者，图在执行前核对它声明写出的范围；执行时仅在该范围仍属于指定写入时准备输入。局部重写只替换覆盖的子资源，跳过保留旧版本，可能部分写入的失败使该范围失效。MSAA resolve 的自发光遮罩指定场景 Pass，颜色则允许使用本帧后续灯光标记写入的结果。需要提前声明消费者时，可用 `reservePass` 留出位置，取得生产者句柄后用 `definePass` 填写访问和回调。每个预留位置必须恰好定义一次。

`RenderedFrame::color` 是线性 HDR。显式开启 `RenderFrameOptions::display.enabled` 后，`displayColor` 提供 Tone Mapping 后的 `RGBA16_Float` 线性颜色。关闭显示处理或 Tone Mapping 未成功时，`displayColor` 为空，HDR 仍可消费。开启 FXAA 时，边缘判定使用感知亮度估计，滤波从线性纹理采样，像素步长由输入纹理尺寸计算。`DisplayOptions::fxaaQuality` 默认 High，使用八步端点搜索和 0.75 亚像素强度。Low 使用四步，提高低对比跳过阈值，将亚像素强度设为 0.5。FXAA 未写入时回退到同帧的 Tone Mapping 结果。两种颜色都借用到下一次渲染、resize 或 Renderer 析构，`render()` 继续仅返回 HDR。

Renderer 把 `resize(width, height)` 接受的物理帧缓冲尺寸作为显示网格。关闭 SSAA 时，场景网格按 `RenderFrameOptions::renderScale` 逐轴四舍五入，每轴最少 1 像素。默认倍率为 1.0，非有限值或非正值回到 1.0，大于 1.0 的请求限制为 1.0。Renderer 只在场景目标准备成功后提交有效尺寸对和倍率，失败时保留此前的尺寸、倍率和历史。普通路径的 resize 沿用已接受的倍率，后续提交按该帧选项重新决定。SSAA 激活后，resize 只更新显示请求，提交时先验算目标尺寸和预算。两个 Viewer 均按帧检查物理帧缓冲。实际场景或显示尺寸改变后释放旧网格的历史和池内目标；四舍五入结果相同的倍率共享历史。投影采用显示宽高比，场景深度、速度、抖动及按场景像素定义的镜头半径沿用场景尺寸。Tone Mapping 在显示网格双线性读取 HDR 候选，FXAA、SMAA 和时域诊断也写显示尺寸。

`RenderFrameOptions::dynamicResolution` 默认关闭。开启后，Renderer 为当前视口读取较早完成的帧图 GPU 区间。区间包括场景重建和显示处理，呈现及工作台 UI 独立于计时。控制器用最近八个有效样本求平均，超过目标耗时的 108% 时降低倍率，低于 85% 时尝试恢复。每次移动 1/16，限制在 `minimumScale` 与 `renderScale` 之间。切档后重新采样，经过十二个新档的有效样本后才允许再切档。窗口尺寸变化沿用此前倍率并清空窗口，切换视口或预算则从上限重新测量。相同控制配置下，切档前提交的旧档位计时按标签丢弃。只有场景 HDR 发布成功且场景目标匹配时记录样本。`RenderedFrame::dynamicResolution` 报告模式、计时能力、目标倍率与已读均值，实际附件尺寸以 `sceneExtent` 和 `displayExtent` 为准。无计时能力或样本期间沿用当前倍率。

SMAA 1x 同样读取 Tone Mapping 后的线性显示颜色。第一阶段按感知亮度在 RG16F 写入两个方向的边缘，第二阶段使用 AreaTex 和 SearchTex 搜索拐角、斜向与轴向图案，写入 RGBA16F 的四向权重。邻域混合读取这些权重并在线性显示颜色中滤波。工作台可选择边缘、权重或最终合成。两个诊断阶段和最终合成都使用同帧 Tone Mapping 作为回退。AssetManager 缓存线性查找表，DisplayRenderer 持有引用并调度 Pass，RenderGraph 管理中间输出。查找表来源、许可与采样约定记录在 [SMAA 参考资源](../resources/shaders/third_party/smaa/README.md)。

### 抗锯齿与镜头组合

|模式|不透明、遮罩和透明|采样与抖动|工作台 UI|
|---|---|---|---|
|场景 MSAA|几何覆盖按样本解析，Blend 参与场景颜色解析|可叠加一个显示 AA。时域重建请求强制场景 1×|UI 在场景后绘制|
|原生 TAA、TAAU|刚体速度和深度参与重建，Blend 包围区限制历史反馈|场景 1×、Halton 抖动。可叠加 FXAA 或 SMAA 之一；时域重建请求旁路镜头残影和快门|UI 在显示处理后绘制|
|FXAA Low/High、SMAA 1x|读取已合成不透明和透明的线性显示颜色|在 Tone Mapping 后选一个。可接 MSAA、手动抖动或时域重建；同时请求 SMAA 与时域诊断时显示后者|UI 在空间滤波后绘制|
|Afterimage|混合场景 HDR 中的全部可见颜色|可用 MSAA、手动抖动和一个显示 AA。同屏历史按连续场景帧累加；时域重建请求旁路|UI 在残影合成后绘制|
|Shutter Blur|使用不透明和遮罩刚体速度，透明包围区域保留当前颜色|实际场景 1× 且无抖动，允许一个显示 AA。首帧及旁路时可记录 Scene 姿态，待启用时再生成快门速度|UI 在快门合成后绘制|
|实时 SSAA（OpenGL）|HDR 镜头处理后通过 `post.ssaa` 低通到显示尺寸，再执行色调映射|每轴 1.5× 或 2×，无抖动、时域重建、动态分辨率和 MSAA|显示网格上叠加工作台|
|SSAA 参考|面积平均作用于高分辨率场景 HDR。当前参考夹具验证不透明字形、细杆与斜边|离屏固定投影、每轴 4×、无抖动，先在线性 HDR 回采样再做 Tone Mapping|参考回放无 UI|


宿主保存的 Volume 在 Renderer 的帧参数副本上按视点生效。全局与球形 Volume 共享权重和稳定的优先级顺序。连续设置按权重混合，离散设置与旁路从权重达到一半的覆盖取值。雾对象仍在 Scene 管理世界介质，Volume 在渲染前决定此视口启用的雾、曝光、色调、调色、景深和镜头。工作台控制与保存经过 UTF-8 校验的 Volume 列表。阶段面板读取宿主实际呈现的分支，体积切片和时域诊断时显示场景显示阶段的旁路。窗口位深、设备预算、历史和导出诊断不存入配置。

实时 SSAA 使用独立的 `RenderFrameOptions::ssaa`，默认关闭。Renderer 只在帧选项副本中暂停冲突项，保留宿主偏好。按显示物理像素逐轴向上取整，检查设备报告的纹理尺寸上限，预算默认 2048 MiB。单视口规划值按每个内部像素 192 字节、每个显示像素 32 字节预留，覆盖约十二张内部与两张显示 RGBA32F 等价附件。该估算不约束驱动驻留、切档时短暂并存的旧目标、可选效果额外分配或其他视口。先准备低通程序和显示尺寸的独立 RGBA32F 目标，场景颜色、发光与深度通过实际格式分配和帧缓冲检查后整体替换。尺寸、预算或分配失败先降档至 1.5×，再试原生尺寸，仍失败保留可用旧目标。倍率、滤镜与原因见 `RenderedFrame` 的 SSAA 字段。实际网格变化清空视图历史。低通执行失败时显示阶段仍可采样当帧此前的 HDR 候选。

SSAA 的场景、深度、速度、景深及 HDR 镜头合成保留内部尺寸。景深 CoC 仍以显示像素表达，近层扩散和远层采样分别使用内部与显示尺寸的实际两轴比例。泛光金字塔按显示网格构建，在内部网格合成。Box 使用源纹素和输出足迹的相交面积，Tent 对半径为一个显示像素的可分离三角核逐纹素积分。两者只计图内权重并归一化。滤后 HDR 由 Renderer 保管至下一次渲染、调整尺寸或销毁，显示投影保持稳定。

景深在现有 HDR 重建与后处理之后调度，曝光继续测量未经景深处理的场景。使用正向视深、焦平面和透视相机推得的焦距得到带符号弥散半径，单位为显示像素。半分辨率层分流近远场，近场先计算源弥散圆的水平截面，并在其等深范围内累积横向颜色，再按剩余纵向半径收集。双边合成保留焦点和遮挡。HDR 效果在成功写出时继承实际采样候选的坐标网格，景深据此对齐深度。MSAA 无单采样深度时使用原 HDR 候选。景深失败时保留 HDR，CoC 诊断不可用时可继续常规景深。半分辨率和合成阶段须使用同一版共享深度源码。透明颜色跟随不透明深度，第一版不独立重建多层透明的弥散。

两个 Viewer 都显式启用显示输出。DisplayRenderer 在曝光前可使用场景调色 LUT。白平衡以场景线性 Rec.709 的 RGB 倍率开始，再应用以 .18 中灰为支点的对比和基于亮度权重的三组 RGB 色轮。光栅从 32³ 个 shaper 网格点烘焙 RGBA16F 图集。shaper 先取四次方根再取对数，给低对比的近黑区保留更多结点。设备支持时由 Compute 复制同一结点到 3D 纹理。图集在每个 B 平面采样，再插值相邻平面。只有当前参数和程序修订实际写出的结果会缓存。烘焙与采样端使用最近成功编译时捕获的同一版 shaper，3D 失败时可使用兼容图集。调色采样不可用时显示保持手动或自动曝光的常规曲线。常规显示程序独立编译，缺少调色 shaper 时可冷启动。色调映射保留指数曲线，也可用 Hable 的 Filmic 拟合。拟合在曝光后的线性 RGB 上工作，用可调白点归一化，白点以上映射到显示白。窗口呈现负责一次 sRGB 编码，Vulkan 的 sRGB 附件使用硬件转换，普通目标由呈现 Shader 应用标准分段函数。可选抖动在编码域按实际窗口各通道位深扰动量化阈值，直接写入可表示的码值。OpenGL 在这次绘制期间旁路驱动抖动，随后恢复窗口状态。硬件 sRGB 目标先把受扰值转回线性，再由附件编码。可选镜头阶段在显示线性域、最终编码之前做以像高为单位的逆向畸变、径向色差和暗角。RGB 通道分别限制径向系数，使最远角落也保持正导数。颗粒由每帧时间及亮度调制，HUD 由宿主在这些阶段之后绘制。 [Filmic 拟合](https://filmicworlds.com/blog/filmic-tonemapping-operators/)Vulkan Viewer 单帧缺少显示结果或无法绘制呈现画面时，对已获取的交换链图像清屏并提交呈现，下一帧继续尝试。Vulkan Viewer 每次取得交换链图像时都同步其尺寸，Renderer 对已经有效的同尺寸请求直接返回，首次分配或后续 resize 失败时会继续尝试。OpenGL 的 ImGui 在画面呈现之后绘制。Renderer 根据有效目标生成实际帧的 `CameraView`，resize 回退时 Editor 仍使用实际显示帧的视图进行拾取、选框和 Gizmo 操作。

`RenderedFrame::displayLensRemapsCoordinates` 标识常规显示候选是否实际通过畸变、径向色差或裁边缩放。OpenGL Viewer 将实际提交到窗口的画面类型交给 Editor。只有窗口呈现场景且坐标和相机投影对齐时，Editor 才启用视口拾取、选框和变换 Gizmo。诊断或镜头预览结束当前拖动，保留场景树选择。暗角、颗粒和镜头绘制失败后的普通场景仍可拾取。

宿主可设置 `RenderFrameOptions::exportSceneDepth`。实际以 1× 绘制并成功发布颜色时，`RenderedFrame::sceneDepth` 借用同帧的 D24S8 深度附件，有效期与 HDR 相同。宿主在绘制前将它转换为 `TextureAccess::ShaderSample`，按最近邻采样红通道即可取得 [0,1] 的设备深度。透视投影下该值随视距非线性变化；背景清为 1，透明队列保留已有深度。默认关闭导出。多采样场景只解析颜色，因此即使请求深度也返回空指针；原采样档位与颜色结果照常发布。

`RenderFrameOptions::exportDepthHierarchy` 可借用 `RenderedFrame::sceneDepthHierarchy`。底级与当前单采样设备深度共用场景光栅网格，包括抖动。底级用逆投影得到正向视深，RGBA32F 的 R/G 保存各区域的最近和最远不透明视深，单位为世界单位。只含背景的格两个分量均为零。每一级向下取整，最末格吸收奇数末行或末列。给定底级纹素，在第 L 级应使用 `min(basePixel >> L, extentAtLevel - 1)` 定位。每轮计算仅读前一级、写本级，帧图完成全部子资源后才发布。需要使用该附件的宿主先转换整张纹理到 `TextureAccess::ShaderSample`，以左下角为原点按层级取样。借用期限与 HDR 相同。

Hi-Z 默认关闭。每次依据当前计算管线反射的 X/Y 局部尺寸安排派发，Z 维必须为 1。实际多采样、OpenGL 4.2、缺少 storage image 能力或层级构建失败时，层级附件为空，原场景颜色与可用深度照常发布。层级资源由 MeshRenderer 持有，在不透明与透明阶段之间生成，随实际请求尺寸重建，关闭请求后释放。

`RenderFrameOptions::screenSpaceReflection` 的 `enabled` 和 `exportTrace` 都会请求屏幕空间反射追踪，后者单独请求追踪附件导出。MeshRenderer 复用法线粗糙度和 Hi-Z。请求导出不透明颜色时，追踪从独立快照读取。其余情况直接读取透明绘制前的主 HDR，金字塔与合成写入独立目标，最后再写回主颜色。HDR 金字塔与 Hi-Z 共用每 mip 的存储图像调度，底级每个 RGB 纹素的权重为 1，归约时使用所覆盖的底级纹素数做线性颜色加权平均。追踪阶段在屏幕直线内插值倒数视深，按 Hi-Z 单元边界跳步，降到最细级后按厚度与二分细化命中。着色器按接收面粗糙度对相邻 HDR mip 取样并插值，距离、边缘、厚度和光滑度决定置信度。`RenderedFrame::screenSpaceReflectionTrace` 的 RGB 为线性辐亮度，A 为置信度。屏外和未命中纹素全零。[McGuire 与 Mara，屏幕空间射线遍历](https://jcgt.org/published/0003/04/04/paper.pdf)

启用 SSR 合成时，内置 PBR 材质阶段独立产生环境镜面光和 BRDF 响应，两项包含材质 AO。着色技术通过 `supportsReflectionTerms` 声明这两个线性输出，只有法线粗糙度契约的技术仍可参与反射追踪。独立阶段使材质镜面数据分配或写出失败时仍能保留法线、AO 和反射追踪。合成在独立 HDR 候选中使用 `原颜色 + 置信度 × (命中辐亮度 × BRDF 响应 − 原环境镜面光)`。缺少环境图时，原环境镜面光为零，命中使用 Fresnel 响应。成功的候选在透明阶段前回写主颜色，并在请求时作为不透明 HDR 导出。回写在发出绘制前失败时，载入的主颜色仍然有效。泛光自发光遮罩、深度和刚体速度沿用原始几何阶段。未命中、合成未完成、不兼容材质或级联着色调试使用原有不透明照明。

宿主可用 `ScreenSpaceReflectionOptions::measureTrace` 为一次场景提交请求测量。共享着色器判定限定了朝向相机且低于粗糙度上限的有效不透明纹素。诊断读取同帧追踪置信度，在瓦片内统计命中与未命中，再用 Compute 归并到缓冲区。ShaderLibrary 仅配对同一版本的追踪与计数变体。场景发布且命令已提交后，宿主可通过 `Renderer::readLastScreenSpaceReflectionMetrics()` 读回两个计数，成功但无候选时二者均为零。结果有效至下一次 `renderFrame`。瓦片、读回缓冲和提交状态由帧图持有，诊断阶段失败时返回无结果，主照明仍按原路径执行。

透明材质的 `transmission` 描述光学透射率，`opacity` 仍控制排序混合中的覆盖率。Auto 材质开启透射后进入透明队列，Blend 可直接使用透射，显式 Opaque 和 Mask 保持原分组。材质保存世界单位的法向厚度、现有折射率及每世界单位的线性 RGB 吸收系数；MaterialSystem 负责向前向程序绑定参数。该材质路径当前通过程序接口和工作台设置。

MeshRenderer 在透明绘制前复制主不透明 HDR（含已应用的 SSR）和与其对齐的正向视深到独立单采样附件。内置前向程序中 `engineScreenSpaceInput` 槽在不透明阶段读取 AO，在透射绘制中读取不透明背景。RHI 可在同一个透明阶段内按槽归还原绑定。这样前向固定光源和 Forward+ 仍使用各自既有管线，自定义透明绘制也保持槽位。旧 AO 采样器名仍由 Renderer 识别。

折射使用平行界面近似，按折射向量与法线的夹角换算入介质路径，从投影出射点附近取样。折射邻域和回退的当前像素都过滤出射点前的表面。全部无效时透射辐亮度为零。透射在漫反射与出射辐亮度之间分配，保留直接与间接镜面份额。玻璃继续按对象从远到近混合，检测原不透明深度并排除自身对时域速度的写入。互穿的玻璃共享同一不透明背景，覆盖关系保持对象排序近似。实际多采样及不可用的背景保留常规透明。体积雾与透明相交的合成责任由后续雾阶段按各透明片元深度处理。[Khronos 体积材质规格](https://github.com/KhronosGroup/glTF/blob/main/extensions/2.0/Khronos/KHR_materials_volume/README.md)

### 解析雾参考路径

`RenderFrameOptions::analyticFog` 默认关闭，消光和高度衰减均以 m⁻¹ 表示，参考高度采用世界 Y，雾距是相机沿真实射线的最大距离。MeshRenderer 在不透明光照和 SSR 回写后先准备折射输入，再调度解析雾阶段。用光栅投影反投影同一网格的设备深度，天空沿该像素射线积分到雾距。高度介质在相机高度求初始消光，沿世界 Y 积分指数密度，并在近水平时使用连续极限。阶段在载入的线性 HDR 中混合 `L + T·C`，同时乘 `T` 衰减自发光遮罩，两张附件均保留 alpha。原不透明导出和折射输入仍是入雾前的辐亮度。雾化 HDR 随场景进入时域重建及镜头、显示链。

`RenderedFrame::sceneFog` 给出实际状态。零消光、非法设置、实际多采样及级联伪色诊断均可旁路，阶段在绘制前不可用时保留原附件。当前解析雾和视锥网格覆盖不透明表面、背景和内建材质的普通透明片元。排序和加权透明在混合前按自身深度计算 L + T·C，自发光按同一路径的透射率衰减。着雾变体须反射片元阶段实际访问的雾参数块，核对当前模式所需的成员名称和类型，以及体积采样器维度，并与本帧实际合成阶段的雾采样约定匹配。雾纹理只在内建着雾绘制期间借用采样槽，任一绑定失败或绘制结束时归还原有绑定。加权透明完成目标合成后才发布其着雾绘制数量。透射材质仍读取不透明的原始折射快照。每个有效背景样本只积分玻璃出口到其表面或天空之间的雾，再计算玻璃内吸收与界面透射。玻璃着色结果再经过玻璃前方的雾。体积后段从玻璃出口沿折射样本的现态雾列积分到背景，保留完整光学厚度。这样可以保留亮雾后的微弱散射，也能正确衰减高亮背景。着雾玻璃前方仍共享普通透明的时域雾采样。

体积合成按片元中心与相邻雾列实际中心的距离重建 XY，边缘夹紧到首末列。对每列先沿自己的射线积分至同一个片元视深或该列的射程上限，再双线性插值累计散射与透射，最后合成当前像素的表面颜色。玻璃后段对每列独立截取出口至背景的区间，以最小光学厚度为公共衰减项，在线性域混合剩余透射后还原光学厚度。最坏情况下采样四列，玻璃后段也可能遍历四次深度区间，不增加雾纹理。

体积诊断按需用片元阶段读取实际写出的雾切片，并发布独立的瓦片尺寸显示图。消光用 σ/(1+σ) 映射，源项与累计散射用 `1−exp(−RGB)`，透射保持线性。诊断图只在实际体积合成成功时发布，缺失时工作台继续显示场景。

帧图可选借用指定阶段的 GPU 时间戳对象，在本阶段的资源转换之后测量其命令。Vulkan 的独立阶段查询在两端加同队列执行依赖，排除前后阶段的重叠，启用诊断会增加 GPU 同步开销。OpenGL 的时间戳在前序工作完成后记录。体积计时按视口槽和世代归属，与场景时域历史键独立，读回不等待 GPU。只有成功阶段发布样本，体积合成只接收实际体积路径。显示的帧龄从该视口记录到读回计算。 [Vulkan 时间戳](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdWriteTimestamp2.html) · [OpenGL 时间戳](https://docs.gl/gl4/glQueryCounter)

### 视锥介质网格

`FroxelFogOptions` 请求将全局雾参数和场景的局部介质注入视锥网格。MeshRenderer 持有两张 `RGBA16F` 三维图像及参数缓冲。分配先检查两个图像的合计预算。预算收紧时在本帧导入前释放超预算的旧网格，原生纹理由 RHI 在安全时回收。本次场景网格向上取整，奇数边缘瓦片用实际覆盖区域的中心反投影。各层远边界为 `near * (far/near)^(i/N)`，首段从相机开始。注入在各段中点读取全局指数密度，保存介质颜色和消光。积分从近到远累积散射与透射，使用世界米尺度的实际视线段长度，并在每条射线上截到雾距。RGB 保存累计散射，A 保存累计透射率。

SceneNode 持有可选的盒形或球形 `FogMedium` 和自身变换。场景提取将可见节点的介质和仿射世界矩阵复制到 `RenderFrameInput::fogMedia`，宿主也可直接提供。Renderer 拒绝非法的消光、反照率和矩阵；按保守屏幕包围盒为每个 XY 瓦片构建候选表，跨近面的介质扩大到全屏以保留近面内的段。旧介质保留中点和正弦调制。指定 `FogDensityProfile` 时，注入把未归一化的列中心视深射线变换到单位球或盒。照明可抖动，介质覆盖与消光仍使用固定列中心。沿中心射线求各段与体积相交的区间。均匀介质直接按覆盖率计算平均消光，柔边和三维值噪声在相交区间用四个中点求积。介质边缘宽度以局部半径或半边长为单位，速度按局部单位每秒给定，`RenderFrameOptions::time` 驱动噪声平移，CPU 按 256 格的重复周期折回相位。GPU 记录步长为 112 字节，最后一个 vec4 存格坐标偏移和基础入射强度。基础源项按各介质的反照率、消光和基础入射强度累加，灯光另用反照率和消光计算散射，基础强度为零仍可受光。消光单位始终为每世界米。段内仍假定平均密度，位于同一层内的薄介质与遮挡面可能产生部分深度误差。全局消光为零时仍可启用局部介质。ShaderLibrary 编译前核对本次展开中实际读取的独立存储声明，保护列主序、字段偏移、记录步长和候选表起点。声明不兼容时，两道计算保留上次成功发布的程序。工作台和 Viewer 报告实际上传的介质数和瓦片候选条目。设备不支持体积路径或候选表超出存储范围时沿用可用的全局解析雾。

方向光散射可独立开启，前向绘制、阴影和介质注入共用方向光启用判定。入射传播方向取方向光的照射方向，出射方向从体素指向相机，HG 的 g 限制在 [-.95, .95]。全局介质使用独立的 RGB 反照率，局部介质沿用自身反照率。注入累加各介质的散射系数并除以总消光，乘方向光入射辐亮度、相函数与可见度。保留光色和强度的独立输入，在写入半精度介质图像前限制结果。MeshRenderer 借用本帧表面阶段的单区阴影深度或 CSM 图集，体积样本无接收平面，仅使用世界纹素对应的常量偏置，和表面共享裁剪、图集与 PCF 核。级联按实际正向视深进行相邻级混合。帧图仅在阴影已写入时供 Compute 读取。沿用表面阶段的顺序选择已发布的级联图集或单区深度，两个来源均不可用时启用可用的无阴影方向光程序。帧状态记录实际模式和投影数量。

局部灯注入直接读取已发布的 Forward+ 参数、灯数据、簇范围和索引。体素按瓦片中心与自身正向视深查簇，光源与表面共用距离衰减和聚光锥角权重。近面内首段直接检查同一份上传灯表。局部照明可按每个采样点的预算选取有贡献的灯，与方向光散射累加。体积优先复用覆盖雾距的表面灯表。表面使用固定少灯模式或雾距大于相机远面时，体积按需独立构建灯表，表面簇边界和索引容量保留原值。生产端、普通前向、加权透明和体积读取端均核对成功编译时的共同簇地址约定。帧图以可选 Compute 读取声明同步完整缓冲范围，灯表未发布或地址约定不兼容时保留基础体积注入。体积注入从局部光照阶段借用同一份阴影图集及瓦片布局。点光按立方朝向选面，聚光使用单瓦片。接收体素在各采样点深度进行 PCF，表面仍按接收平面修正深度。阴影采样按每点预算启用，有效缓存可复用，写入、布局或管线不可用时局部灯保持无阴影散射。体积注入沿用表面已分配的瓦片，预算不足或固定少灯模式未分到瓦片的灯仍有无阴影散射。

每个连续视图在 Renderer 的历史槽保管两份未积分介质。启用体积历史后，注入可在格内抖动。注入、重投影和积分以列中心射线确定雾距内的有效段，采样点离开雾距时回到中心射线。历史阶段把当前格中心重投影到上一帧，过滤散射源项，沿用当前消光。出视锥、光照或介质突变会降低历史权重。切镜、网格或雾距变化以及着色器换代时重新初始化。开启历史时，部分段合成用当前消光在积分结果的两端重建历史散射，历史图像只在 Compute 之间读写。历史不可读取时积分和合成都使用现态介质。只有成功参与最终体积合成的历史才发布。

`FroxelLocalLightingOptions::depthSamples` 控制层内局部入射光积分。默认取单点，聚光束展台在 64 层中每层取 6 点。CPU 把设置限制为 1–8，写入 `FogGridParameters::sampleOffset.w`。多点路径把有效视深段等分，在各段中心独立查簇、计算锥角衰减和可见度，再平均源项。时域启用时沿 Z 的偏移以子段为单位。介质覆盖与消光沿用本层积分，灯光采样数不增加三维图像数量。每个子段分别受灯和阴影灯预算约束，计算开销随采样数增长。极窄的光锥和遮挡仍受有限采样间距限制。

`FroxelFogOptions::budgetTileLimit` 默认为零，调用方指定的尺寸及原有超限回退保持不变。聚光束预设以 4 像素起步，允许按当前场景物理尺寸增大到 8 像素。调度时用向上取整的列数二分求解预算内最小可用边长，不修改请求值。局部介质覆盖、时域历史键、合成和透明雾都使用同一实际网格，`FroxelFogStats::tileSize` 报告成功合成的边长。先保证介质和累计图像，历史仍受剩余预算限制。手动输入边长会关闭自动调整。即使达到上限仍无法容纳两张图像时，保留原有预算回退。

合成阶段按不透明视深取上一层累积值，用当前体素的消光和颜色积分剩余段长，段末透射下溢时也保留段内解。ShaderLibrary 在注入、积分和合成三者最近成功编译的版本使用相同网格约定时才配对，其中包括共享深度文件及其传递 include。帧图在两张三维图像成功写入后才为合成准备采样，缺少体积路径时用同一绘制阶段的解析变体。`RenderedFrame::froxelFog` 报告实际网格字节数或降级原因，`exportIntegrated` 请求借用当前累计纹理。没有请求导出时，三维写入只服务于本帧合成。

`Material::weightedTransparency` 为粒子等可近似材质启用加权混合。着色技术声明 `supportsWeightedTransparency`，沿用原固定或分簇光照及阴影。MeshRenderer 在不透明背景准备后把这一子队列绘制到两张 RGBA32F 临时附件，使用原不透明深度进行只读测试。第一个附件累加 `HDR × alpha × 权重` 和 `alpha × 权重`，第二个累加同样加权的泛光及 `−log(1−alpha)`。权重取 `max(.01, alpha²)`，透过率通过指数恢复为各层透过率的乘积，完全覆盖的单层透过率限制在百万分之一。相同加法混合状态同时用于两张附件。

合成按累计权重归一化颜色和泛光，以总覆盖率混到主目标。排序透明在加权层之后绘制，透射继续从加权阶段前的纯不透明背景取样。含透射的玻璃和排序敏感的材质沿用原队列。加权着色器与普通前向程序按最近成功编译的同源版本配对。着色器版本不兼容、累加不可用以及实际 MSAA 帧均回退到原有序绘制。设备缺少 RGBA32F 混合能力时，主 HDR 和泛光使用支持混合的 RGBA16F，并保留有序透明。多采样目标和解析目标使用同一颜色格式。加权层保留不透明深度和刚体速度，粒子之间的三维遮挡关系由加权近似表达。[McGuire 与 Bavoil，加权混合 OIT](https://jcgt.org/published/0002/02/09/) [Vulkan 格式能力](https://docs.vulkan.org/spec/latest/chapters/formats.html)

`RenderedFrame::hdrResourceName` 记录帧图为 HDR 导出实际选中的资源名。临时目标池可以把同一个分配交给不同阶段复用，使用帧图资源名可稳定识别当前输出。

宿主可设置 `RenderFrameOptions::exportOpaqueColor`，在实际以 1× 绘制时借用 `RenderedFrame::opaqueColor`。快照按实际场景尺寸逐纹素复制线性 HDR RGBA，包含清屏背景、不透明与遮罩表面。像素与同帧设备深度处于同一光栅网格，包括本帧抖动。借用期限与 `color` 相同。帧图从不透明阶段的输出版本复制颜色，之后透明阶段载入同一主场景颜色、泛光遮罩和深度，按原顺序混合且只测试深度。灯光调试标记和后处理在快照之后执行。选项默认关闭。复制失败或场景实际使用多采样时，该字段为空，主场景照常发布。采样前按场景附件的规则准备 `TextureAccess::ShaderSample`。

宿主可用 `RenderFrameOptions::jitterPixels` 为本次栅格化指定位移，单位是实际渲染目标像素，正 X 向右、正 Y 向上。每轴限制在半个像素以内，非有限分量按零处理。Renderer 按各轴尺寸换算为 NDC，给场景的投影和视锥应用偏移；光源阴影投影独立。`RenderedFrame::jitterPixels` 记录生效值，返回的 `view` 继续提供稳定投影与拾取射线。默认偏移为零。

`useHaltonJitter` 开启后，具有非零世界键的视口按连续成功发布的 HDR 帧循环选取八个像素偏移。序列取 Halton(2,3) 索引 1 至 8，减去该窗口的均值 (57/128, 1/2)。各视口单独推进；显式切镜、失败后恢复、世代变化或重新开启时从第一项开始。零世界键使用零偏移。关闭序列立即恢复手动 `jitterPixels`。该选项可单独观察光栅抖动，稳定速度、相机与拾取继续使用原坐标。

对已导出深度的帧，宿主将左下角为原点的整数像素和该像素的设备深度传给 `RenderedFrame::worldPositionFromDepth`，可以得到世界空间表面位置。函数从像素中心减去本帧实际抖动，按附件宽高分别换算到稳定相机的 NDC，再反投影。背景深度 1、无效深度、越界像素、无深度附件或无法反投影时返回空值。计算使用调用方提供的深度值，无需额外 GPU 读回。

`RenderedFrame::previousStableView` 保存该视口上一次连续成功提交的稳定相机值。同一槽位的两次提交必须来自同一世代、输入入口、非零世界键和相机。其他槽位可穿插提交。同槽更换世代会取代旧记录；关闭视口时可调用 `releaseViewHistory(viewId)`，过期世代的释放通知不会清除新记录。首帧、切镜、本 Renderer 的有效附件尺寸变化或该槽中间一帧缺 HDR 时重新开始记录。共用上下文的 Renderer 各自维护渲染目标，另一个视口 resize 后仍可继续使用本视口的附件和历史。初始尺寸无效时，等待第一次有效 resize 再创建目标。宿主用当前和前一稳定视图分别投影同一静止世界点，将两次透视除法后的 XY 差乘以 0.5 即得当前 UV 减前一 UV；两帧的光栅抖动均不计入位移。运动物体还需要该表面点前一帧的世界姿态。

`RenderedFrame::viewHistoryStatus` 说明本帧稳定相机快照的连续性。空帧返回 `NoOutput`。有 HDR 时优先报告零世界键 `UntrackedWorld`，其次是宿主请求的 `ExplicitReset`。新槽或显式释放后为 `FirstFrame`；已有槽先核对世代（`GenerationChanged`），然后报告最近的目标变化（`TargetChanged`）或本槽上一次未能发布 HDR（`PreviousFrameFailed`）。可用记录依次核对世界、入口与相机身份，对应 `WorldChanged`、`InputChanged`、`CameraChanged`。全部匹配时为 `Continuous`，此时可读 `previousStableView`。目标改变即释放全部姿态；每个已登记视口仅保留诊断所需的槽记录，关闭后用 `releaseViewHistory` 回收。

`captureSceneHistory` 默认关闭。开启后，具有非零世界键、实际以 1× 绘制的视口可从 `currentSceneHistory` 借用稳定输出网格上的 RGBA32F 纹理。RGB 是镜头效果、Bloom 和曝光处理前的场景线性颜色，包含场景中的透明混合；A 是最近写入场景深度的表面到相机的正向视空间 Z 距离，单位与世界坐标一致，背景为零。透明材质沿用前向深度写入规则。对稳定 UV 加本次像素抖动除以附件尺寸，在场景 HDR 中双线性取色，在深度中取最近纹素并用逆投影还原距离。场景透明度不存入历史。

每个开启捕获的视口按需分配两张目标，均成功分配时每像素合计 32 字节，在瞬态池计数之外。同一槽连续两帧捕获并成功发布 HDR 后，`previousSceneHistory` 指向上一张，写入目标与读取目标交替。切镜或捕获失败中断前图；成功 resize、关闭捕获、切到实际多采样或释放视口时回收对应目标。公开纹理借用期到下一次渲染、resize、释放该视口或销毁 Renderer；Vulkan 对在途资源按 RHI 退休机制处理。单独开启捕获时，显示仍使用当前帧 HDR。

开启 `exportReprojectedHistory` 会同时请求场景历史、刚体速度及其有效位。连续捕获时，`reprojectedSceneHistory` 可供宿主检查每个稳定像素的前帧来源，作用域与本帧 HDR 相同。在当前稳定 UV 加光栅抖动处取最近的速度、有效位，再从稳定 UV 减去该速度，到上一帧稳定网格双线性取 RGB、最近邻取正向深度 A。越界、无效速度、当前或前图背景输出全零。缺少前帧、实际多采样或该通道执行失败时指针为空。此诊断尚未比较前后表面深度；遮挡变化时可能看到另一表面的历史颜色。当前 HDR、显示及存入下一帧的历史各自独立。

`exportDepthValidatedHistory` 在原始重投影之后另行导出 `depthValidatedSceneHistory`。着色器对同一刚体表面点插值前姿态的裁剪坐标；当前引擎透视投影的前帧 clip.w 等于正向前视空间深度。速度附件保持 RG16F，有效性附件保持 RGBA8。内置程序在 R 写原有效位，在 G、B、A 按高位在先写入该正浮点深度的 IEEE 754 高 24 位，保留指数与高 15 位尾数。无效表面全零。仅在可见不透明队列所有实际配对速度程序都声明 `supportsPreviousViewDepth` 时使用该深度，旧材质继续提供原始重投影。开启验证沿用同一速度绘制和同一组附件。

验证逐像素比较预期前深度与重投影图 A 中的最近前图深度，将绝对差限制在 `0.01 + 0.01 × 预期前深度` 以内。绝对项以世界单位计量。两个深度都必须为正；拒绝的像素四通道均为零，通过的像素保留整组原始重投影值。相机和刚体自身沿 Z 移动均使用前姿态比较。深度阈值相近的不同表面仍可能通过；透明层沿用前向深度与速度写入规则。

`exportColorClippedHistory` 会同时生成上述输入并导出 `colorClippedSceneHistory`。在稳定输出网格上采集当前 3×3 线性 HDR 邻域，边界钳制到图内，在 YCoCg 空间分别求三轴最小和最大值。从当前中心颜色向通过深度验证的前色沿直线前进，取仍在该盒内的最远点，再转回线性 RGB。盒内历史保留原色，盒外历史各分量使用同一个插值比例。A 保留已验证前深度，已拒绝的位置保持全零。裁剪差值可由验证图与裁剪图的 RGB 相减得到；这一步独立于显示曝光。

开启 `exportTemporalResolve` 时，每个视口另有一对可交替写入的目标。每张目标用 RGBA32F 保存反馈后的线性 RGB 和本帧稳定深度，用 RGBA16F 保存历史权重、样本数、当前未混合亮度及近期亮度波幅，两张共 48 字节/像素。上一帧反馈成功时，重投影及后续诊断取其累积颜色；只有原始捕获可用时，诊断仍可读取原始捕获，反馈从纯当前色及一个样本重新开始。两个反馈附件同时写出并随有效 HDR 发布后才推进。切镜或拒绝历史的像素权重为零。通过验证的像素按上一帧对应位置的样本数提高权重，静止且亮度稳定时最多为 7/8；速度每增大 8 像素/帧或相对亮度变化增大 1，权重分母相应加 1。此导出供宿主检查，显示曝光在其后处理。

设置 `exportForegroundMotion` 可在 1× 光栅网格上读取 `foregroundMotion`。它在当前场景深度的 3×3 邻域内取最近纹素；中心等深时优先中心，多个更近的等深邻居按行、列递增次序选第一个。RGBA32F 的 RG 为该纹素的稳定 UV 速度，B 为对应表面点的预期前视深度，A 为所选表面的当前正向视深度（世界单位）。无前姿态的前景保留 A、其余通道为零，整个邻域为背景时四通道为零。纹理已在抖动后的光栅网格上，独立于稳定场景捕获；原始速度仍可逐像素读取。可见不透明程序须支持前深度。

`nativeTaa` 把场景采样、重建和显示串在同一帧图中。它只在本次提交使用 1× 场景及视口自己的 Halton 抖动，进出模式会中断原历史。以最近前景的速度重投影、用配套预期前深度验证、在当前邻域裁剪并混合。若最近前景的当前深度与中心相差超过 `0.01 + 0.01 × 中心深度`，拒绝这次表面重投影以保护新露出的边缘。反馈权重使用同一速度回查样本数。HDR 颜色取稳定反馈的 RGB，透明度单独从当前抖动画面重建。随后以它作为高光提取、Bloom 合成和镜头处理的优先场景输入；单项不可用时回退到当前 HDR。色调映射和显示 FXAA 仍在最后。场景始终使用线性光照单位，显示曝光变化无需换算历史。帧的 `nativeTaaApplied` 表示此帧已写出供后处理选择的重建颜色。

原生 TAA 和 TAAU 将表面重投影与静止轮廓的覆盖率累积分开处理。静止相机下，抖动会让同一输出像素交替采到不同的表面。此时对应关系是同一像素的覆盖面积，不能把前景的速度和深度直接当成背景的运动信息。

**静止时按完整抖动周期重建。** 固定使用 7/8 的历史权重会产生指数衰减，即使场景完全静止，最近采到的相位仍会随帧序轮换并主导轮廓亮度。内置八点 Halton 序列重复时，正确的稳定目标是八个采样位置各贡献 1/8。

- 每个视口的 `TemporalPhaseWindow` 在历史连续、去抖动视图和投影均不变时才开始记录。第一轮收集八个不同的光栅位置，第二轮逐像素与八帧前相同位置的样本比较。连续记录满 16 帧后，每帧加入新样本并淘汰最老的样本。只有最近八个都通过验证的像素才等权平均线性 RGB，反馈权重记为 7/8、样本数为 8。深度始终取当前帧。
- `temporal phase sample` 在输出网格上写入颜色和正向视深度。原生网格将点采样与抖动校正后的双线性采样各取一半，兼顾细线对比度和过渡稳定性。TAAU 使用已对齐到显示像素的重建色。比较时要求同相位的背景和表面分类一致，深度差不超过 `0.01 + 0.01 × 旧深度`，逐通道色差不超过 `0.01 + 0.05 × max(|新值|, |旧值|)`。非法值或超出半精度范围的值不能进入平均。
- 同时检查中心与最近前景的速度、有效性及预期前深度。每帧位移须小于 1/32 输出像素，限制八帧累计漂移。透明物没有独立速度，按前后帧姿态、变形、只读材质快照和贴图用途判断。如果发现变化或缺少可靠的覆盖信息，就排除对应透明边界。真实动画、反射和光照变化仍可能引起局部帧差，尤其是变化与抖动同周期或低于阈值时。
- 九张 RGBA16F 目标按需分配，八张旧样本和一个当前写槽避免同一纹理同时读写。占满后每个输出像素额外 72 字节，计入 `RendererMemory::sceneHistory`。相机移动、历史断开或必要写入失败时清空计数。关闭时域重建、更换重建模式、重建渲染目标或释放视口时回收。独立厂商升频路径不使用这组样本。

**启动和回退。** 样本不足或完整周期着色器不可用时，按下列规则估计覆盖率。完整周期中无法通过验证的像素改用常规几何重投影和运动降权。

- 仅在历史连续且未抖动的视图和投影矩阵都未改变时，Renderer 将重投影阶段已经导入的上一帧累积纹理传给反馈阶段。反馈阶段通过帧图额外读取原始速度和有效位。TAAU 按显示网格取历史，按稳定 UV 加本帧抖动查光栅网格。
- 当前或前帧透明覆盖处不走静止分支。最近前景和输出 3×3 邻域内采到的每个表面都必须有有效运动，速度低于每帧 0.001 个光栅像素，当前视深与自身预期前视深相符。最近前景单独检查，防止低分辨率光栅上的前景在显示网格中漏采。
- 反馈附件的 B 保存当前未混合亮度，A 记录近期波幅。以亮度差绝对值 `d` 更新波幅 `max(15/16 × 旧波幅, min(d, 旧波幅 + 5/8 × d))`。静止候选即使未通过表面重投影也能积累波幅。中心亮度变化超过 `1.5 × 旧波幅 + 0.01` 时不采用覆盖历史。这样一次亮度跳变不会立即让相同幅度的反向跳变通过。
- 共面细线可能整帧漏采。若两帧 3×3 邻域都在同一表面，九点亮度变化均在各自波幅范围内，且至少一个邻点的 RGB 跨帧距离不超过中心的一半，保留裁剪前的累积颜色。
- 分层轮廓要求旧中心深度在当前邻域存在，当前中心深度也在旧邻域存在。跨层时还检查当前亮度与已累积亮度之差，防止用同深度的相邻物体解释真实的遮挡解除。把上一帧同一像素的累积颜色限制在当前 3×3 RGB 范围内。两种覆盖分支都只混合线性 HDR 颜色，历史权重为 `n/(n+1)`，其中 `n` 是上帧样本计数与 7 的较小值。深度始终取当前值。计数饱和后是指数平均。持续闪动区域内同幅度的真实变化仍可能延迟响应。
- 不满足静止条件时保留几何验证、YCoCg 裁剪和运动降权。移动前景新覆盖一个像素且找不到匹配历史时，仅在轮廓处沿运动主轴对本帧做三点积分，中心权重 3/4，两侧各 1/8。历史权重仍为零，解除遮挡不借用旧前景。

`backend_render_parity --capture-taa <空目录>` 在两端的序列图旁输出 `wire.csv`。原生及 0.67 倍输入分别记录静止和横移停机后的四个八相位周期。坐标为左下原点的稳定 UV，抖动以场景像素计。valid 表示所选前景有正的预期前深度，depth 为实际回查深度，accepted 为深度验证结果，status 为 ViewHistoryStatus 枚举值。current、resolved 和 hdr 分别为当前重建、历史混合及最终线性 HDR 的红通道。

`upscaler` 可选择 `Spatial`、`NativeTaa`，或在场景低于显示网格时选择 `Taau`。默认 `Spatial` 请求沿用兼容的 `nativeTaa` 开关。Renderer 为 TAAU 选择显示尺寸的捕获、深度验证、裁剪和反馈网格。重建从稳定输出像素中心加场景抖动 UV 后采样当前 HDR 和场景深度。前帧位置按归一化稳定速度回查显示历史，运动惩罚使用场景像素。若两网格相同或显示历史申请失败，Renderer 使用场景网格 TAA。重建无有效颜色时沿用同帧 HDR 候选。`appliedUpscaler` 报告实际重建方式，`upscalerFallback` 记录原因。TAAU 写入显示尺寸的 HDR 后，Bloom 和无深度镜头效果沿用该网格。HDR 消费者可从 `color` 查询实际尺寸，深度和速度仍来自 `sceneExtent`。

TAAU 以两轴中较大的实际场景/显示比值计算 `log2` 偏移，下限为 −1.5 个 mip 层。`MaterialSystem` 把这项视图参数传给材质，内置前向、速度和法线阶段共享遮罩取样。光源阴影和环境、阴影纹理沿用各自的采样规则。反馈之后，提交 HDR 的阶段用四邻域作低强度锐化，逐通道限制在中心和四邻域的范围。写回历史的颜色和当前帧透明度沿用原值。

`UpscaleFrameInput` 用帧图句柄传递 UI 合成前的场景 HDR、设备深度、稳定速度和有效位，并携带场景与显示尺寸、归一化光栅抖动、连续帧间隔（秒）、显示曝光、历史重置和透明区域。场景 HDR 预曝光为 1，速度是当前减前帧的 UV 位移，适配器可用场景宽高换算像素后再转换原点、方向和单位。`UpscaleOutput` 提供线性 HDR 候选及实际输出尺寸，后处理只选择已成功写入的图资源。同帧候选无效时继续使用当前 HDR 并完成显示处理。

场景相机的连续性决定抖动相位与帧间隔。`resetHistory` 取决于前一帧可否复用反馈。反馈阶段失败仍能发布正常 HDR 和相机记录，随后一帧用当前重建重新建立反馈。原始场景捕获继续供历史诊断读取。

Renderer 记录请求方式、该方式的可用性、实际生效方式和最终降级原因。Windows x64 Vulkan 可选加载 FidelityFX 3.1.4、XeSS-SR 2.0.2 和 DLSS Super Resolution 310.9.16。RHI 通过厂商入口协商 Vulkan 扩展和特性，在图形与计算共用的队列上录制 SDK 命令。RenderGraph 先将场景颜色、深度和速度置于可采样状态，将输出置于可写状态。适配器在该帧命令缓冲中派发并保留声明的退出状态。后处理依次选择已写出的场景 HDR、原生 TAA 或 SDK 结果，以优先级最高的纹理继续制图和显示。

XeSS 输出与场景颜色保持相同的线性 HDR 格式。帧图将它视作覆盖写入，允许首帧从未定义内容开始。RHI 对该访问在 GENERAL 布局中同步计算读写，以允许 SDK 在阶段内部读取自己的写入。

DLSS 会在同一 GENERAL 布局中清除并用计算着色器写入输出图像。它的输出同时声明存储和传输目标用途。进入及退出放大阶段时，RHI 同步 Compute 读写与清除命令；直接读取未进入显示链的 HDR 输出也沿用该访问范围。

Renderer 每个视图槽位持有独立 SDK 历史和 HDR 输出。场景尺寸变档、切镜和未成功提交触发历史重置；显示尺寸变更重建 SDK 历史。外部方式的 Halton 抖动相位数按较大的放大倍率平方增长。SDK 私有资源经帧 fence 延迟销毁。三家使用场景像素中的反向稳定运动与单位预曝光。FSR 和 DLSS 接收以毫秒计的连续帧间隔。XeSS 与 DLSS 按 SDK 查询得到的尺寸区间复用质量档，越出区间时重新匹配。RHI 在设备销毁前释放 DLSS 特性和 NGX 设备运行时。显示曝光仍在色调映射阶段使用。缺少 SDK、后端或 Vulkan 要求未满足、SDK 调用失败时使用原生 TAA 候选。

时域阶段把当前可见的透明物体包围盒投影到场景网格，生成 FSR 与 XeSS 可选采样的单通道 R8_UNorm 响应遮罩。FSR 的遮罩跟随场景抖动，XeSS 使用稳定纹素位置。区域内响应适度提高，区域外和空场景为零。遮罩未写出时，帧图仍可向 SDK 提交基础输入，XeSS 按实际遮罩绑定选择创建标志。帧输出同时提供该遮罩的帧内借用视图，用于调试和对照。

- FSR 接入须明确输入输出尺寸、运动比例、抖动、深度约定及可选响应遮罩，按所选版本配置 Vulkan 资源状态。 [AMD FSR 3.1.4 集成手册](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-upscaler/)
- DLSS 接入须按所选 SDK 探测实际适配器，配置输入输出、资源有效期、运动比例与 Vulkan 设备。 [NVIDIA Streamline DLSS 指南](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS.md)
- XeSS 接入须按所选版本检查 Vulkan 所需的设备功能，配置低分速度与深度，或提供适配后的高分速度。 [Intel XeSS-SR 指南](https://github.com/intel/xess/blob/main/doc/xess_sr_developer_guide_english.md)

原生 TAA 和 TAAU 都在前一帧的稳定历史网格上计算双线性权重。最近纹素的正视深度仍供后续运动验证。颜色只保留与该深度差不超过 `0.01 + 0.01 × 最近深度` 的有效采样点，按剩余权重归一。这样可以避免插值时把遮挡物的颜色带入背景。极陡斜面可能只保留部分采样点。未启用前景运动的普通历史诊断仍使用硬件双线性插值。

时域重建同时比较当前线性亮度与裁剪前、裁剪后的重投影亮度，按较大的相对变化降低反馈。可见透明网格没有独立速度。内建光照路径把自发光附件的 RGB 留给泛光，A 记录通过深度测试的透明覆盖率，不透明和裁剪片元写零。替换同名内建着色器时也要遵守这个约定。

原生 TAA 与 TAAU 使用稳定历史网格上的 R8 遮罩。出现透明绘制时，按当前颜色重建的抖动坐标采样覆盖率，有贡献的像素写一。当前像素或按速度回查的上帧位置有覆盖时，历史权重最多为 1/8。遮罩随成功反馈交换，两张按历史分辨率分配。自定义技术、分配或写入失败时，缺失的帧回退到透明包围盒投影的保守矩形。快门模糊和外部 SDK 保留原来的响应路径。

连续视口的 `previousSampling` 与 `previousStableView` 来自同一成功 HDR 帧，包含实际抖动（像素）、渲染尺寸（纹素）及有效显示曝光。切镜、更改重建模式、尺寸不兼容或上一帧 HDR 失败时，该采样快照为空。

帧图返回的当前颜色可供同一批命令继续呈现。Renderer 为该视口记录候选相机、姿态、颜色深度及采样相位；延迟提交的 RenderContext 通过 `recordingSubmission()` 提供本批次的只读凭据。Vulkan 仅在 `vkQueueSubmit2` 成功后确认，同一命令缓冲内再次绘制同一视口或丢弃批次后重新绘制，报告 `PreviousFrameNotSubmitted` 并从纯当前色及第一抖动相位开始。其他批次的提交不会确认旧凭据。OpenGL 的命令按调用顺序提交，使用默认空凭据。凭据在渲染线程访问，GPU 资源仍在 fence 完成后回收。

自发光 Bloom 遮罩保存在光栅网格。用稳定场景作为底图时，遮罩首层的四个采样位置都加上当前抖动 UV，使光晕与底图对齐。首层取得原始底图时偏移为零；金字塔后续各层保持自身网格。场景高光模式直接从选中的同一底图提取。

时域重建的 `temporalDebug` 由显示阶段消费，仅替换 `RenderedFrame::displayColor` 的优先显示候选。诊断阶段失败时仍可选择常规显示；HDR 及持久历史照常推进。速度在光栅网格取样，历史、裁剪差值及权重在稳定网格取样。拒绝图优先读取实际反馈权重，包含通过静止轮廓判断的像素。未用历史时再结合提交前反馈状态、当前与最近前景深度、回查边界和验证后的深度定位拒绝阶段。各视图颜色含义见 README。

**刚体速度。** 设置 `exportSceneVelocity` 后，有效的 1× 帧可借用 `sceneVelocity`（RG16F，每帧 UV 位移，正方向为右、上）及 `sceneVelocityValidity`（RGBA8 红通道，1 有效、0 无效），期限与 HDR 相同。几何阶段复用不透明队列、前向顶点变换和材质遮罩，在单独的两个颜色附件和深度附件上绘制。光栅位置含当前抖动，两组稳定裁剪坐标在片元内各自除以 w，再计算当前减前一。缺少稳定相机、实例键或前姿态的可见表面仍遮挡后方，写入零速度和无效标志；有效静止表面写零速度和有效标志。透明队列与灯光标记不写入。

`renderFrame(Scene&, ...)` 在成功发布速度后，按节点和子网格键保存该次提交的世界矩阵及几何弱引用。下次连续提交中，键与几何均匹配的实例自动取得前姿态。新节点或同槽替换几何从无效开始。关闭速度或速度输出不可用会中断这份记录；同槽切换世界、相机、世代和输入入口遵循前述连续性规则。直接提交输入的宿主自行填写 `key` 与 `previousWorldMatrix`，也可从指定的前次模拟快照提取，控制姿态随模拟推进的时机。

物体瞬移或动画跳转时，宿主在提交之前对节点调用一次 `markMotionDiscontinuity()`。该节点和调用时的全部后代各自递增运动世代。Scene 自动姿态表及显式前后快照都按世代匹配；跨越标记的帧写零速度和无效位，其他子树继续使用其前姿态。多个视口分别与本槽上次记录的世代比较，同一标记可独立生效。之后同世代的连续提交可恢复有效。手工构造帧输入的宿主可直接清空对应实例的 `previousWorldMatrix`。

关闭速度时省去这个阶段。前视图缺失时，若整轮速度程序均通过内置源码和程序代次校验，只清空附件并照常导出。存在自定义程序时仍完整绘制。每种可见不透明材质都需要有效的前向程序，且其注册的 `ShaderPassDesc::supportsRigidVelocity` 须显式声明支持速度变体。内置前向程序已声明；宿主替换程序时默认关闭。ShaderLibrary 保留材质宏，再启用 `ENGINE_RIGID_VELOCITY`；配对时核对两者最近成功编译的源码摘要，避免热重载回退时混用不同版本。实际多采样、程序不匹配、速度附件不可用或其绘制遇到可恢复错误时，这对附件为空。速度绘制错误记录到日志，阶段结束后继续颜色链。此阶段额外借用一组视口大小的附件；刚体运动不包含骨骼或其他顶点变形。

**表面法线与粗糙度。** `exportNormalRoughness` 请求 `RenderedFrame::sceneNormalRoughness`，可独立于速度开启。实际 1× 时按当前抖动和不透明队列重画，使用前向材质的遮罩、法线贴图、双面翻转和粗糙度函数。每个有效片元写 RGBA8：RG 为八面体编码的单位世界法线映射到 [0,1]，B 为材质粗糙度，A 为 1；清屏背景全零。解码时先令 `p=2*RG-1`、`n=(p.x,p.y,1-|p.x|-|p.y|)`，若 n.z 为负，将 n.xy 各自朝零移动 -n.z，最后归一化。采样器采用最近邻，宿主在 HDR 的同一借用期内采样。

此阶段单独借一张颜色附件和深度附件。材质程序需声明 `supportsNormalRoughness` 并实现 `ENGINE_NORMAL_ROUGHNESS`，沿用速度阶段的源码配对及错误处理。多采样、程序或目标不可用时返回空纹理，速度、HDR 和显示仍按各自的结果发布。

`RenderFrameOptions::sceneSamples` 可请求 1×、2× 或 4×，默认为 1×。Renderer 根据两张 `RGBA32_Float` 颜色附件和 `D24_UNorm_S8_UInt` 深度模板附件的实际用途，选取共同支持且可成功分配的最高档位。帧输出报告实际采样数与常驻场景附件的估算字节数。单采样目标同时用于 1× 绘制及接收 resolve 结果，供后处理和宿主消费。

当前实现为有颜色输出的帧提供 `RenderedFrame::sceneSampleFallback`。正常取得请求档位时为 None。协商降级时记录原请求档位的首个失败原因（附件不支持该采样数，或多采样目标创建失败），较低档位的尝试不会覆盖该原因。无效请求按 1× 渲染并报告 InvalidRequest。resolve 未写出结果的帧继续返回空输出；同一请求后续成功发布的 1× 帧报告 PreviousResolveFailed，直到请求或有效尺寸变化并重新协商。

MSAA 开启时，Scene Pass 写入多采样 HDR、Bloom mask 和深度。Light Debug Pass 使用同一多采样颜色与深度，随后 RenderGraph 调度 HDR 和 Bloom mask 的成组 resolve，仅在两者成功后发布结果。OpenGL 使用按格式查询的 renderbuffer 与 framebuffer blit，Vulkan 使用图像采样数、兼容的图形管线和显式 resolve 访问状态。Bloom、Tone Mapping 和 FXAA 继续消费单采样纹理，阴影与显示阶段使用单采样。FXAA 可独立开关。

成组颜色 resolve 接受线性颜色格式，每个单采样目标子资源在同一组中只出现一次。两套后端的能力查询和纹理创建共用这套格式与用途规则。宿主直接调用 RHI 时，先准备两个 framebuffer，在源 Pass 结束后将颜色附件分别转换为 `ResolveSource` 和 `ResolveDestination`，随后在 Pass 外执行 resolve，Vulkan 还需要处于帧录制中。Vulkan 在录制整组 resolve 前后检查本帧的新增验证错误，只有 RHI 返回成功时 Renderer 才发布目标。

多采样场景已写入而 resolve 未产生最终颜色时，本帧返回空结果，下一帧以 1× 直接绘制。Renderer 在释放多采样附件前先清理上帧 RenderGraph 对它们的引用。分配或 resolve 回退后，变更请求档位或成功调整尺寸会触发重新协商。

OpenGL RHI 在顶层 Pass 开始时报告并清除遗留错误。多采样 Pass 临时禁用宿主的 sample mask、sample coverage、alpha-to-coverage、alpha-to-one 和 sample shading，结束后恢复其开关，保留宿主设定的覆盖值和最小逐采样着色比例。Vulkan RHI 每帧记录验证错误计数基线，只用相对该基线新增的错误判断当前输出。Context 的累计诊断仍用于日志和测试。

具有自己世界或实体系统的宿主可以直接调用 `renderFrame(const RenderFrameInput&, const Camera&, ...)`。提交实例包含同一 RHI 上下文创建的共享网格和材质、世界矩阵、局部 Bounds，以及法线贴图和阴影标记。灯光在调用期间借用，HDR 路径可选。连续帧可设置非零的 `historyKey`，换世界时换键，镜头跳切用 `resetMotionHistory`。键为零时，每次提交重新建立历史。同一相机服务多个视口时，宿主可在每次提交的 `RenderFrameOptions::viewId` 中指定视口槽和世代，重用槽位时递增世代。两项默认均为零，保留单视口用法。Renderer 当前保存一套 Afterimage 残影历史，切换槽位或世代时从本次 HDR 重新累积，切回也会重新累积。两种输入入口共用渲染队列、Pass 和帧输出。 Scene 适配函数声明在 `Scene/SceneRendering.h`。它复制世界矩阵、局部 Bounds 和环境路径，共享网格与材质，并在输入的 `lightLifetime` 中持有 Scene 的旧独立灯光集合。复制输入会延长同一批灯光对象的生命周期；Scene 销毁后仍可提交。提取时记录点光顺序与主方向光，之后对旧独立灯的属性编辑仍然可见。节点灯的世界空间副本则由 `nodeLightLifetime` 持有，后续编辑和移除不影响旧帧。手工填入灯光指针的宿主继续负责其生命周期；并发编辑与提交需要由宿主同步。显式提交该结果使用直接提交入口的历史身份规则。每个提取的 `RenderInstance::key` 由节点 ID 与节点内按挂入顺序分配且不复用的 Mesh 槽号组成，使用范围为本世界。可见性、改父和其他子网格是否具备资源均不影响键。新节点使用新 ID。直接提交的宿主可提供自己的稳定键，默认留空仍可渲染。

`Scene::updateAndCollectVisibleRenderNodes` 保持父先子后顺序，隐藏分支仍更新骨骼。视口拾取复用同一次收集并跳过无网格的灯雾。框选用 Scene::visibleNodeMeshBounds 合并节点自身的可见槽，聚焦子树和显式的单槽查询保留各自的范围。遍历节点自身的槽时直接求姿，外部传入的节点与槽仍做归属校验。`Scene` 的播放根索引不拥有节点，随子树挂接、回滚和分离同步。替换播放状态不更换根节点。

宿主可用 `extractRenderFrameInput(scene, previous)` 传入前一次模拟的快照。同世界内唯一匹配的实例把前次的世界矩阵复制到 `previousWorldMatrix`。新出现的实例、已换世界或前次键重复的实例保留空值。宿主选择何时替换前次快照，因此为多个视口提取不会推进姿态。单参数提取只提供当前矩阵，直接提交也可自行提供前次矩阵。

当前 `RenderGraph` 在录制前校验资源句柄、用途和访问范围。当读取显式依赖后登记的生产者时，图按重叠的纹理 mip／层或缓冲区字节建立读写依赖，先执行就绪且登记最早的 Pass。环会在借池或录制前报错。没有前向引用时沿用登记顺序。Vulkan 执行图声明的同步与布局转换，OpenGL 在同一上下文顺序提交。全图执行保留各临时目标到清图。按输出执行时，同一配置的目标可在互不重叠的使用区间内复用。跨资源内存别名仍属后续工作。各场景 Pass 消费 `RenderQueueBuilder` 从帧输入构建的 `RenderItem`。

调序时每个子资源的读者归属到它消费的版本。原地改写排在该版本的读者之后；两个改写同时要求覆盖同一个旧版本时报告冲突。未指定生产者的加载或只读后丢弃先消费登记在它前面的写入。图先收齐所有资源的版本依赖，再安排同一物理位置的覆盖顺序；没有依赖的写入链按链首登记顺序共用纹理。

建图工具可以调用 `inspectRequiredInputs()`，在借池或录制前检查整张声明图。若校验或调序失败，`validOrder` 为 false。否则 `missing` 对每项缺少可能来源的必读声明给出 Pass 名、资源名及首个缺失 mip／层。检查考虑导入范围、生产者的必读前提和可能跳过的覆盖；可选输入允许缺失。分配、转换和回调的实际结果仍在执行时决定，运行日志会区分缺纹理、未定义内容及指定生产者版本不可读。

`sampleIfWritten` 要求采样范围全部已有本次执行的成功写入。`sampleIfAvailable` 允许范围内使用宿主声明已初始化的导入内容。两种可选访问在内容缺失或采样状态转换失败时留空，消费者可继续执行。

```text
RenderFrameInput
  -> RenderQueueBuilder
      -> local Bounds × world matrix
      -> camera frustum culling
      -> shadowCasters / opaqueItems / transparentItems
      -> pipeline / material / mesh 排序
  -> Shadow Pass / Forward PBR Pass
```

不透明队列按 Shader、Material、MeshResource 和距离排序，减少状态切换；透明队列按相机距离从远到近绘制，并在透明阶段关闭深度写入。相机视野外的阴影投影体仍进入阴影队列。默认拟合用灯空间 XY 区间与接收范围相交的投影体扩展深度，未提供有效包围盒时保留额外近端深度余量。

## 4. 模型、场景与资源流程

### 重复几何、户外材质与风汐岛

汽车展厅使用项目键 `viewer-showroom`，与风汐岛共用模板加载与另存流程。`resources/levels/Showroom.renderproj` 持有四个模型引用、摆放、四盏棚灯、九个机位与后处理设置。Example 设置棚拍环境 `Studio.hdr` 和初始效果，项目载入时恢复已保存的曝光、GTAO、SSR 与自发光遮罩泛光。三辆车均为 `resources/objects/showroom/` 下的静态 glTF 外观高模，车窗为有色的不透明反射表面。车灯通过独立灯芯、反射杯、透镜、光导、信号灯和透明罩等几何呈现，发光强度来自材质，不依赖应用逐帧更新。

Viewer 首次启动保留命令行参数。项目替换成功后，两个窗口宿主都通过 `prepareViewerProjectFrame` 重置文档效果，保留设备和诊断选项，应用新场景预设。相同预设重新打开也执行该步骤。随后绑定新项目保存的效果设置，未提供效果段时沿用预设。未成功替换的项目不经过此路径。

风汐岛使用项目键 `viewer-harbor`。新建时，`ViewerProjects::create` 从场景条目的 `projectTemplate` 读取 `resources/levels/Windtide.renderproj`。模板使用正式项目加载器，恢复模型、层级、材质覆盖、灯光参数和机位。初次保存要选择自己的文件。显式打开已有项目或回到已另存的场景时直接读取用户文件，避免先导入一次模板或恢复已删除的模型。

地形、城区、桥梁、码头、林地与远山保存在 `resources/objects/windtide/Windtide.gltf`。该模型只引用同目录下的 `Windtide.bin` 和 `textures/`，重复房屋与树丛复用网格。模型保留基础 PBR 材质，项目另存 Toon、地表和树冠的覆盖。编辑源模型时要保留节点层级、名称和网格标识，重新导入并通过项目保存接口更新来源指纹，验证材质和网格仍然对应。

刚体速度仍输出独立的速度与有效位附件。OpenGL 只有在内置顶点和片元展开源码、宏、程序版次都匹配时，才允许不透明刚体跳过完整材质绑定。进入这条路径时关闭遮罩与贴图采样，回到完整路径时重建材质绑定。相邻且几何、范围、程序、绕序、双面状态和历史有效性一致的项可以跨材质合批。自定义程序、裁剪遮罩和形变保留完整路径。更新内置源码后需核对材质读取和位移输出约定再更新指纹，未核对时自动走完整路径。

内置 Lit 的 `terrainDetail` 与 `foliageLighting` 由材质参数表管理，默认关闭。`MaterialSystem` 从有效材质选择前向宏，刚体速度阶段剔除这两个宏。场景风格强度为零时沿用原光照。静态地表按世界坐标、法线与像素足迹调制漫反射，保留镜面 F0。树冠按绿色占比调制方向光的包裹漫反射和逆光，保留阴影和金属度约束。这是对不透明树冠的近似。对象运动时地表纹理保持在世界空间。旧工程缺少字段时使用默认值，旧程序无法读取带有新字段的项目。

风汐岛的树冠、林地共用色带纹理，各自引用不同的 glTF 共享材质。模板给六个共享材质写入效果，避免逐树重复覆盖导致实例合批拆分。场景代码不按模型名、材质名或槽号判别效果。

`ViewerIsland.cpp` 的 `addHarborEnvironment` 挂接天空、水面和风动植被，设置 `Environment.hdr` 和灯光初值。远山与湖床仅使用导入模型的几何。项目文档恢复可见性、树木变换、灯光和机位。`applyViewerSceneOptions` 提供分簇照明、AO、解析雾和调色默认值，已保存的效果设置优先。

- 天空与湖面由材质选择着色变体。天空只取方向光，不申请分簇局部光缓冲。湖面复用透明阶段的不透明颜色与深度，以视深差控制浅水和岸边泡沫，以多频法线和菲涅耳项混合天空反射。远处按屏幕导数抑制高频波纹。没有额外的平面反射相机。植被的 `Mesh::windBend` 只在提取时改变实例矩阵，阴影与速度共用该姿态，编辑器和拾取仍使用原始几何。
- `MeshLevel::geometricError` 表示相对原级别的局部空间误差。首级为零，后续全零时保留手动语义。具有递增误差的静态网格由 `projectedMeshLevel` 在入队前按未抖动投影、显示高度、最近视深和变换尺度上界选级。按视图保留上次选择，切换阈值带有 ±10% 滞回。预算为零或穿过近裁面时使用原级别。只改本帧绘制区间，不改共享资产或拾取网格。
- OpenGL 的 `drawRenderRun` 对相邻、网格及区间相同、材质和着色状态兼容的默认光照刚体合批。队列按材质和网格首次提交顺序编号，避免地址变化影响等深表面的绘制顺序。镜像方向、接收阴影和历史有效性等必须一致。每批最多 24 项，通过矩阵数组传递变换和有效的上一帧裁剪变换，表面和阴影阶段各自检查可见性。透明、变形、接口缺失或不支持实例绘制时保持逐项绘制。分析器记录绘制调用、实例批次和覆盖项。

### 异步模型预算与缓存

`ModelLoadQueue` 的 `ModelMemoryLimits` 默认限制待消费解码结果为 512 MiB、在途上传暂存为 64 MiB，并设置 768 MiB 的导入缓存软预算。合并订阅只占一份结果额度。后台完成时才核算有效数据量，超限返回可重试的 `PayloadLimit`。单次传输超过暂存预算时允许独占，避免永远没有进展。逐帧上传调度仍按默认 8 MiB、2 ms 推进，不抢占单次上传。

成功交付后由设备线程调用 `AssetManager::importCacheBytes`，按模型 CPU 数组及网格和纹理的逻辑 GPU 字节估算缓存。超预算只清理无外部引用的模型，仍被场景占用的资产可以使估算值持续超限。解析器瞬时分配、程序生成的场景、独立贴图与驱动分配不由这个预算统一约束。

### 星仪展厅与通用模型载入

星仪展厅使用独立项目键 `viewer-orrery`。Example 的 `ViewerOrrery.cpp` 确定程序几何和节点顺序，经与其他展示相同的网格挂接、材质、灯光和雾路径渲染。新建时 `ProjectCameras::bind` 可额外接收近景初始姿态，重开以项目内的相机列表和活动 ID 为准。`ViewerProjects` 通过 `ProjectInteraction` 提供推荐预设、悬停提示和当前场景的主体标识。Editor 只发起切换、切相机或选中主体。OpenGL 宿主在进入和离开展厅时管理临时 SSAA 偏好，该偏好不进入项目文件。

```text
Scene::createModel(path, assets)
  -> AssetManager::loadModelAsset(path)
      -> 路径规范化与 model cache
      -> importModelAsset(path) → ModelImport
          -> ModelNodeAsset：节点矩阵与层级
          -> MeshAsset：CPU 顶点/索引与材质引用
          -> MaterialAsset：ShaderHandle 和材质参数
          -> 材质槽、颜色空间与独立解码的图片
      -> AssetManager::uploadModel 绑定贴图、上传共享 Geometry，成功后发布缓存
  -> Scene::instantiateModel(asset)
      -> SceneNode / Mesh 运行时树
      -> Mesh 实例引用共享 MeshResource 和材质
      -> Transform 保存导入节点矩阵
  -> Scene::attach 接收子树所有权
  -> Mesh::source 保留共享 MeshAsset，AssetManager 缓存模型版本
```

导入器在同一文件快照上复用摘要，按槽的候选顺序选择首个可解码且 UV 可用的来源。未采用的候选仍影响版本。提取单张嵌入图会检查容器、材质和完整引用，跳过无关的几何、BVH 与动画构建。完整模型的有效性由完整导入验证。

同步入口命中同一模型身份时不会重复 Assimp 导入，同一路径、字节内容、采样设置及色彩空间的贴图共享 `Texture2D`。模型首次加载时，`AssetManager` 为每个 `MeshAsset` 创建并缓存 `MeshResource`。实例共享 `Geometry`，持有独立的 Transform 与材质覆盖。CPU 顶点和索引由 `MeshAsset` 持有，场景 `Mesh` 保存局部 `Bounds`、材质与几何资源引用。

导入器按父先子后登记 `ModelAsset::nodes`，保存本地矩阵、父节点、源路径以及可取得的 glTF 节点索引。glTF 含蒙皮或动画时，解析副本用临时名称把源节点索引带进 Assimp，发布时恢复显示名。同名关节通过源节点身份连接，只有名称且匹配多个节点时诊断并拒绝发布。原有节点矩阵保留导入器给出的单位和轴向转换，例如 Collada 的根节点缩放。

`MeshAsset::deformation` 共享只读绑定数据。关节记录模型节点索引与网格绑定局部空间到关节绑定局部空间的逆绑定矩阵。glTF 按源蒙皮关节数组建立调色板，从原始 accessor 读取逆绑定矩阵和所有成对的 `JOINTS_n`、`WEIGHTS_n`，缺省逆绑定使用单位矩阵。每顶点用共同的精确尺度累加 binary32、UNorm8 和 UNorm16 影响，以权重和关节索引排序，取前四项后按最大余量法量化到总和 255。零有效影响保持全零。现有 `MeshResource` 通过位置 6 的 UInt16 整数和位置 7 的 UNorm8 上传。Morph 保存按原顶点索引排列的网格局部增量和网格默认权重，缺失属性流留空。glTF 节点按目标顺序单独保存可选初始权重，省略时继承网格默认权重。glTF 原生 accessor 支持内嵌缓冲、GLB、外部缓冲与稀疏覆盖。供 Assimp 读取的副本省去原生导入器消费的关节、形变和动画输入，原文件的依赖摘要保留。形变导入关闭合点、面重排和网格合并，项目来源版本为 `schema3`。静态路径保留既有后处理和项目身份。同一导入网格同时挂接不同蒙皮时给出诊断并拒绝发布。

glTF 的 `ModelAsset::animations` 持有原始通道，按源节点索引绑定当前场景的节点。时间按原 accessor 的秒数保存。通道保存局部平移、旋转、缩放或每节点的 morph 权重，保留 STEP、LINEAR 或三次样条及样条切线。归一化整型旋转和权重按源 accessor 类型解码。分配时间或输出数组前验证密集视图和稀疏覆盖的字节范围及索引，按展开后的数组及轨道、片段记录累计计入单模型 64 MiB 预算。未知插值、无效采样数据或预算超限会报告路径并拒绝发布。

其他格式从 Assimp 复制局部 TRS 样本和轨道两端行为，以明确提供的 tick 速率转为秒。节点名称必须能解析到唯一导入节点。轨道标为 `ImportedSamples`，调用方可识别源插值及切线不可用。速率缺失、通道无法唯一绑定、样本无效或含有无法映射的旧式网格动画时，记录原因并省略相应片段。模型继续发布基础网格及其他有效片段。

Scene 层的 `sampleModelPose` 读取共享模型，以原始秒值求单片段或双片段姿态，在局部 TRS 中混合，并按父先子后合成模型空间矩阵。缺项取源静止变换，morph 以挂接节点覆盖值或网格默认值为静止输入，结果按挂接网格和目标顺序保存。glTF 动画节点保留原始 TRS，支持带符号及零轴缩放的局部变换。线性旋转和双片段旋转混合采用归一化最短弧。三次样条保留符号及切线，以键间秒数缩放切线并归一化采样后的旋转。Assimp 样本在分段间采用线性或球面线性插值近似，尊重导入的轨道两端行为。相同时间使用最后的样本。需要补入旧来源的旋转或缩放时，无法分解为 TRS 的静止矩阵会使命令失败。

有蒙皮、morph 或动画的模型实例根持有 `ModelPlayback`，维护独立的两条播放时间轴、速度、播放开关、循环和混合值。Scene 接受宿主提供的帧间隔或单步请求，完整求值成功后才发布只读姿态。运行时节点以该姿态的局部矩阵覆盖导入局部矩阵，再在左侧乘实例编辑矩阵。只有参与混合的片段随时钟推进，全部到达边界时自动停止。影响当前采样的跳转、片段切换和跨循环边界更新运动世代。源节点离开所属实例时恢复导入局部矩阵，整棵实例重新挂接会恢复其当前播放状态。现有网格热更新入口仍保留涉及形变的旧绑定。打开项目时从来源重建实例、节点与网格挂接。

实例可用来源节点、网格挂接与目标序号覆盖单个 morph 权重。ModelPlayback 对候选姿态应用覆盖，全部校验成功后发布。已提取的姿态与共享 ModelAsset 保持原值。恢复动画后按当前片段和时间重新采样。

OpenGL 工作台选中导入节点即可在 Animation 控件选择两段片段、各自定位、调整混合权重、播放、暂停、循环或调整速度。检查器暂停时按播放方向步进 1/30 秒片段时间，零速时禁用。底层单步接口接收非负实秒并乘播放速率，因此检查器传入的间隔先除以速率绝对值。ModelPlayback::stepped 只计算下一份时间配置。命令实际发布时才求姿和校验采样结果。采样失败保留原姿态与历史，零步长保持固定采集姿态。选中具有 morph 目标的网格槽，可以在 Morph Targets 调整权重，用 Use Animation 恢复当前采样值。两种宿主都在绘制前按自身的帧时间推进一次播放器。通过 `--model=<路径> --play-model` 可导入并播放首片段，包括 Vulkan Viewer。姿态范围可被当前裁剪范围容纳时，宿主同时调整预览机位。v4 项目在层级后写入 `animation 1`。播放器以实例 ID 定位，核对导入版本和来源内容，片段按名称和同名次序绑定，形变按来源节点路径、模型挂接、目标名称和同名次序绑定。写入两个片段各自的秒值、混合、速率、循环、播放开关和手动权重。读入先在独立播放器试采样，核对全部文件后才替换同一实例的姿态。v1 至 v3 使用静止姿态，角色旧预设仍由宿主设置初始片段。显式 `--tick` 按指定秒值采样角色已绑定片段，只覆盖显示姿态，保留两个文档时间、速率、混合、循环与形变。下一次播放配置发布强制重新采样。

v4 在动画后写入 `cameras 1`。Application 的 `ProjectCameras` 管理最多 64 个稳定 ID 的机位、当前机位 ID 及独立的实时取景快照。位置和世界上方向用世界坐标，偏航、俯仰和垂直视场用度，要求俯仰绝对值小于 90、视场在 (0, 180) 内、视图投影矩阵有限。宽高比取自实时视口。ViewerSession 在预设构图或候选读取完成后绑定一次会话相机，文档只借用它，恢复和撤销不替换运行期相机身份。无相机宿主可以写入空表，旧格式或空表由 Viewer 建立默认机位。登记、更新和切换使用文档历史，自由飞行和聚焦只改变实时取景。

机位后为 `effects` 段。场景风格使用默认值时写版本 1。非默认值写版本 2，在 `background` 后增加 `style`，记录模式、强度、受光余弦过渡半宽和线性 RGB 暗部色调。版本 1 读取时使用材质原貌。OpenGL 与 Vulkan Viewer 在准备项目时分别绑定宿主帧选项，`ProjectEffects` 只交换项目拥有的字段。无绑定的文档可以保留读入的效果，旧版和空段按预设初始化。背景、体积网格及历史设置、屏幕空间遮蔽和反射、泛光、径向模糊、水波与快门参数按命名分组存储。后续按字节长度嵌入至多 4 MiB 的 Volume 文本，首项承载场景基值（雾、曝光、色调、调色、景深和镜头），其余按原顺序保留，重名不合并。时钟和波纹启动时刻、诊断、GPU 预算、显示链启用、抗锯齿和分辨率沿用宿主。只读校验和准备在候选中完成。

`RenderFrameOptions::sceneStyle` 按视图传给 MeshRenderer。内置前向光照在 HDR 直接光阶段重映射漫反射的入射余弦，用片元导数限制分界宽度，压低粗糙非金属的高光，间接漫反射单独乘暗部色调。固定灯和分簇灯共用这条路径。保留阴影、AO、间接镜面、发光和专用 Toon 材质语义。户外天空和水面使用同一强度调制各自的着色。切换风格不重写材质或增加全屏通道，原卡通后处理仍在合成后独立运行。

面板只将白名单内的变化交给命令。拖动预览占用文档历史，松开提交一次，取消时恢复原值并保留重做。记录发起预览的控件所在弹窗，外来弹窗中断会取消拖动，原取色器内的操作可以继续。诊断画面拒绝效果差异，仍可切换宿主诊断。镜头畸变可阻止拾取，但不阻止调节效果参数。新增雾所需的体积开关随同一个命令交换。打开新项目时先清除上一个项目的效果，再应用新预设和显式存档，关雾状态不会被已有局部雾强制覆盖。

工作台操作通过 `editPlayback` 记录编辑前后配置，完全相同的状态不进入历史。指针拖动由 `PlaybackPreview` 持有开始时的播放器，独占历史预览并只冻结目标实例的时钟。松开先恢复再提交一次，取消不截断重做。时钟推进只改变采样时间及到达结尾时的播放状态，不占用历史。撤销或重做从命令记录的时间开始继续。

场景帧快照持有形变网格及其当前局部姿态。Scene 按来源的网格挂接位置取得 morph 权重，并将网格节点与关节节点都合成到含导入根矩阵的模型空间，实例放置单独保存在绘制矩阵。每个关节以双精度计算 `inverse(G_mesh) * G_joint * inverseBind`，从绑定网格局部到当前网格局部，完成相对变换后再转为单精度调色板。CPU 参考路径先应用 morph 增量，再按非零关节权重计算位置，对线性部分用逆转置求法线。奇异关节线性变换沿用 morph 后的法线，以变换后的切线和副切线恢复正交性与手性。来源缺失或网格矩阵不可逆时，快照标记形变不可用。

Renderer 按设备均匀块字节上限准备 `Skin` 调色板。关节表超限时按三角形非零影响拆成连续面批次，在批内重新映射关节，保留原材质范围与完整索引缓冲的面号。形变目标的增量按当前实例权重合并到辅助顶点流。前向、深度阴影与表面信息着色器共用形变函数，先应用增量再蒙皮。队列的保守局部包围盒包含各关节对 morph 后范围的变换以及零权重路径。不支持的自定义着色器或无法准备的形变资源会报告诊断。

速度阶段使用同一面批次的当前和前次网格局部调色板，同时读取前次 morph 位置增量。Renderer 只在图完成后为成功绘制的实例记录姿态，延迟提交后端还要等待前一批的提交凭据。各视图按对象、槽、几何、范围及运动世代匹配。场景帧失败、镜头或视图切换、几何更换和不连续播放均使旧形变姿态失效；随后成功绘制的帧可恢复连续运动。

Viewer 创建的默认地板经同一个 `Scene::attach` 入树。Example 用 `MeshAsset` 描述几何，经 AssetManager 创建 `MeshResource` 并加载 sRGB 木纹。地板快捷入口与材质面板共用异步换图命令。

场景节点可持有一个 `SceneLight`，与外观网格或雾独立共存。灯的位置取节点世界原点，方向取局部照射向量经世界矩阵线性部分变换后的单位向量，非均匀缩放会改变斜向向量的方向。作用范围、光强和锥角不跟随缩放。层级隐藏、灯关闭或照射方向退化时不提取该灯。Renderer 仍支持一盏主方向光，先取旧集合的首个方向光，否则取可见层级里首个已开启且方向有效的方向光。独立灯和节点灯分开持有，点光与聚光的世界空间副本进入原有表面、阴影和体积路径。

Viewer 初始化完成时，`Scene::promoteLightsToNodes` 将示例按旧接口创建的独立灯一次性转成层级节点。转交后旧的借用指针失效，已提取快照保留原集合。经典示例为点光源配上同节点的灯体网格。灯体共用轴对齐的立方体几何，材质的 HDR 自发光颜色独立于点光照明参数，由 PBR 场景 Pass 写入场景颜色和 Bloom mask。灯体不投影。场景提取从同一世界矩阵读取灯体和灯的位置。显式开启的旧渲染调试标记包含聚光灯。

Scene 独占根节点，并与提取结果共享旧独立灯光集合的生命周期。每个 `SceneNode` 独占其子节点和 Mesh 实例，节点是声明为 `final` 的具体类型。用具名的 `std::unique_ptr<SceneNode>` 调用 `scene.attach(std::move(node), parent)` 时，成功才转移所有权，失败后可用同一个指针重试。`Scene::reparent` 拒绝跨场景节点和循环关系，保留节点地址、ID 和局部矩阵。`Scene::detach` 将子树的 `unique_ptr` 交回调用方。`getChildren()`、`getRootChildren()`、`getMeshes()` 和 `GetAllLights()` 返回集合的常量引用。遍历时可用 `const auto&` 访问条目，需要传递借用指针时用 `.get()`。调整树或追加元素后应重新取得迭代器。

节点只保存自身的可见开关。生成绘制、阴影候选和拾取时统一遍历可见网格，隐藏父节点会跳过整棵子树。恢复父节点时仍遵守子节点自己的开关。Editor 的场景树始终列出隐藏节点。Editor 跨帧保存场景 ID、节点 ID 和可选的稳定 Mesh 槽号。槽号在列表重排后保持不变，节点 ID 在换父节点后保持有效。Scene 的 ID 索引借用根节点和全部已挂载后代。attach 登记整棵子树，detach 移除其所有条目，场景内改父保留条目。`Scene::findNode` 通过该索引解析 ID，切换场景或子树已摘除时，Editor 清除失效选择。

项目可以通过 `AssetManifest` 注册根目录内的相对 URI。清单用 `assets-v1` 头、条目数和逐行的 32 位十六进制 ID 与带引号路径保存。宿主负责持久化流和实际文件操作，移动后调用 `relocate`，复制后为新 URI 注册新 ID。读取过程中发现重复 ID、重复路径或越出根目录的相对路径会拒绝整份候选。路径只做词法规范化，不合并大小写或符号链接。无清单时继续使用绝对路径。

`ModelSource` 的缓存身份键由 Assimp 版本、内存布局 schema、UV 翻转选项和 ID 或路径组成。导入结果另存 `ModelVersion::projectSourceVersion`，由导入路径决定。静态导入的几何、层级和子资源身份延续原有行为，项目来源版本沿用 `schema2`，缓存身份使用 `schema3`。模型的内容版本另行计算。Assimp 每次导入从本次持有的文件快照读取主文件及伴随文件，贴图解码复用相同快照。按相对 URI 排序后将文件和内嵌图的可用状态、原始字节 FNV-1a 摘要汇总；该摘要仅用于发现变化。网格和材质按各自唯一源名生成子资源键，缺名或重名时报告歧义，不按数组顺序继承。glTF 中符合 Assimp 自动命名形式的 `meshes_数字`、`materials_数字` 和带 `-数字` 后缀的名称也保守地视为歧义。普通加载命中已发布身份时直接复用。显式 `reimportModelAsset` 重读依赖并重新构造模型，只有图片键、颜色空间、采样设置和内容摘要相符才复用已上传的图片。原实例仍持有旧资源。

场景实例各自保留共享的源网格，脱离树后仍可使用。主线程可在帧间将最新发布的资产传给 `Scene::refreshModel`。该命令先收集当前场景中模型、网格和材质身份均匹配的实例，随后统一换用新几何与基础材质并仅让更换几何的槽位失去前姿态。节点层级、变换、网格槽位和已有的显式材质覆盖保持不变，未覆盖参数立即继承新基础值。缺名、重名或无法匹配的项继续持有旧版本。具名子网格按网格键、子网格 ID、材质槽与当前 LOD 匹配，允许源段重排及范围移动。手工指定的索引段（含偏离原 LOD 声明的具名段）没有跨版本身份，即使新缓冲仍然足够长，也会保留原版本并记录节点与槽号；此命令不增删层级。

RenderContext::submitTexture 返回设备线程独占的上传凭据，返回前复制像素。输入或设备拒绝时返回空，主机异常可传播。围栏查询错误会抛出，领取时尚未完成或已领取则返回空。暂存统计只计算紧排有效字节。OpenGL 通过同上下文命令顺序立即提供可采样纹理。Vulkan 将复制和 mip 生成录入同一独立命令缓冲，在图形队列提交一次，凭据保留纹理、暂存缓冲与围栏。轮询就绪后只能取走一次纹理，释放凭据时回收暂存。提前销毁只等待本次提交，等待失败时持续轮询至成功或设备丢失。独占暂存和未领取纹理随凭据立即回收，无需推进下一帧。已领取纹理沿用帧延迟回收。凭据必须先于设备销毁。同步 createTexture 保留原语义。

JobSystem 按组限制未完成作业数量，每组最多 64 个任务，前置依赖只能引用组内更早的任务。I/O 与 CPU 各自按就绪顺序调度，每类连续派发三项交互任务后，若有后台任务等待则先派发一项后台任务。任务和完成回调均在锁外执行。失败或取消后等待已领取的任务退出，依赖不再启动。线程数可配，两项均为零时由所有者手动推进。线程池拒绝工作线程发起的自等待，由所有者关闭，停止受理后撤销、等待、通知并释放。两个 Viewer 初始化时通过 ModelExecutor 注入作业池。

设备线程为项目创建独立的 AssetManager，调用 initializeModelRequests 注入执行器和世代。管理器拥有 ModelLoadQueue 并保持地址稳定，宿主通过 AssetManager::request 申请普通载入或显式重导票据，借用队列轮询、取消并排空。管理器析构时先销毁队列，随后释放缓存。异步请求携带项目世代、资产修订号和消费者标识，显式重读源，同身份仅最新受理请求可发布。默认一个 I/O 线程、两个 CPU 线程，受硬件并发度限制。依次运行主文件快照、Assimp 解析、外部图片快照与解码。解析期间由 Assimp 临时发现的 MTL 和外部缓冲仍在解析线程同步读取，避免阻塞等待子任务。各阶段共享本次导入独占的数据，不借用设备与场景。队列与未领取事件均有上限，满时拒绝请求。工作线程完成后通过原子发布移交结果，设备线程轮询并驱动上传，每个已受理请求只返回一次就绪、失败或取消事件。宿主按世代及消费者核验目标，Scene::attachModel 通过场景与父节点标识重新查找，复用实例化和挂接。关闭时封闭入口、失效世代、撤销候选并等待正在运行的解析结束。宿主取走剩余事件后释放资产和设备。每次受理分配独立订阅票据，交付前可通过 onCompletion 登记一次设备线程回调。宿主无活跃场景请求时仍然轮询，只有匹配订阅号才更新场景。提交字节按作业归集，设备线程可查询阶段、终态原因及是否适合重试。项目内同一队列对当前修订、规范化路径、资产身份和选项相同的普通请求共用一次导入及上传，沿用首个订阅的优先级。显式重导总是新建候选，受理后使同身份旧候选失效。每组最多同时保留 64 个未交付订阅。每帧先推进所有已有作业并查询退休，再交付一个事件。已确定的共享结果在各订阅领取前显示 AwaitingDelivery，后续普通请求和显式重导均不改变该结果。单独取消只终止对应订阅，最后一个取消才停止上游。已发布模型保持可用，项目关闭撤销尚未领取的结果。

ModelLoadQueue 的 requestTexture 与模型共用执行器、项目关闭和图源修订顺序。为交互换图保留独立的一个请求位置，执行器已满时仍需稍后重试。模型的 pending、帧预算和统计只覆盖模型。设备线程单独调用 pollTexture，每次最多提交一张图，领取唯一终态后才能再次申请。取消未提交的任务可以提前交付，后台只持 CPU 数据。已经提交则等围栏退休，查询异常后不再领取，关闭允许等待。单图可与模型在同帧上传，宿主需考虑额外上传成本。

TextureSource 记录文件路径，模型内嵌图还记录图片引用。AssetManager::textureSource 用弱引用查询活跃纹理的来源和字节摘要，releaseUnusedModels 清理失效记录。直接传入的内存图片使用独立键域，与程序化设备纹理一样没有可重开的文件来源。换采样和同步 loadVariant 可提供预期摘要，读取内容不符则失败。内嵌图使用模型快照的尺寸上限读取容器，重新解析后仅解码目标图，单图解码器的长度限制在提取后检查。独立图片与模型共用发布裁决，不更改已发布纹理的采样器。应用层在领取后负责复核编辑目标和槽位。

ProjectDocument 持有历史和文档实例表。两个 Viewer 都在构造预设后创建文档，绑定预设创建时的唯一对象名称与网格槽，再为每个导入根分配持久 ID。ModelVersion 保留来源 AssetId 及导入选项。文档以 AssetId 或根目录相对 URI、UV 翻转和材质子资源键区分共享材质，以根实例 ID、节点路径、网格槽与几何子资源区分实例。匿名或重复的子资源以内容摘要、项目来源版本和索引共同限定。自动编号、空名及同级重名节点的整个子树也受版本约束。保存时复核运行时子树和已发布模型，逐层比对节点名称、子节点、原始网格槽号及几何来源。

`render-project-v2` 沿用 v1 的预设键、实例数量和逐条实例 ID、URI、AssetId、UV 翻转标记，随后写网格段和材质段。上限 32 MiB 和 4096 个导入实例。读取旧 v1 时按原始材质绑定恢复 `materials 1`，不改当前几何、LOD 和槽可见性。v1 和 v2 均不含灯雾段。

`ProjectDocument::lighting()` 将预设的根级灯雾叶节点及新建的独立灯雾纳入同一份 `EditHistory`。命令按节点 ID 和修改前值复核，支持预览后恢复旧值再提交，错误值不会清除重做分支。移除独立节点后由命令目标持有，撤销时恢复原 ID 和灯序。有灯体网格时仅移除照明组件，材质和槽仍可独立恢复。复制只复制灯或雾及其局部变换、可见性。通用子树编辑和导入模型挂灯仍在规划中。

`render-project-v3` 沿用 v2 的实例和网格材质格式，在模型清单后、网格段前增加 `lighting 1`，最多 4096 个条目。预设按唯一原名匹配，新增项使用 32 位小写十六进制持久 ID。依次记录是否存在、局部 TRS 和显隐、可选光源参数（含衰减、锥角、阴影）及可选介质参数（含柔边、流速和基础入射）。删除预设独立灯雾也有明确记录。打开 v1 或 v2 时使用本预设初始灯雾。加载先校验候选、模型来源和材质网格，再挂入新节点，挂接失败收回本批节点。成功后才切换旧对象并清理历史。

当前保存版本 `render-project-v4` 在 `lighting 1` 后、网格段前写入 `nodes 1`。普通预设节点按初始名称路径及同名次序登记，导入根以持久实例 ID 登记，子节点追加来源路径。文档的 `ProjectNodes` 将这些键映射到运行时节点，记录初始局部状态，灯雾和灯体变换只由对应灯雾段写入。每行包含带引号的键、显隐、位置、旋转角度、缩放和按列展开的来源矩阵。载入核对键集合、来源矩阵和编辑值。仅在整份候选校验成功后写入编辑层，不写回模型或采样矩阵。v1 至 v3 的普通节点恢复初始状态，角色旧预设仍自动布置地板。保存后清除节点脏标记，保留历史分支。

`hierarchy 1` 按父先子后记录所有在场节点的持久键和父键，同父节点按出现次序排列，根键为 `root`。独立灯雾使用 `lighting/` 加灯雾段的键，仍限定为根下叶节点。旧项目按来源恢复层级。模型槽按导入时登记的来源树寻址，不依赖当前父子关系或同级顺序。应用先解析完整有序关系，灯雾段临时挂入新增节点，场景一次换树成功后移除旧灯并发布其余数据。失败时收回临时挂接，原树和历史保持不变。

`ProjectDocument::reparent` 把多选的最高层节点按原场景顺序追加到新父下。保持局部保留 E，保持世界按 `inverse(P新) · P旧 · E旧` 求解编辑层，检查行正交、镜像、世界矩阵重组误差，不求来源矩阵的逆。命令核对旧层级和编辑值后一次发布。允许移动完整动画实例，禁止改挂播放器内部的来源节点。`Scene::setHierarchy` 在移动所有权前检查环、重复、缺项和 256 层上限，预留容量后换树，不撤销槽绑定。灯雾和拖入的模型撤离根层时，命令保存其后继身份。原末项没有后继时，记下当时的插入位置，恢复时排在随后异步追加的模型之前。此位置只用于会话内撤销，项目按稳定键保存实际顺序。

v4 的对象表在模型记录之外允许 `group <持久 ID> "<名称>"`。组和模型共享实例 ID 空间。用户导入在异步请求完成并验证世代后通过 `addModel` 提交，构造基线时仍可用 `attachModel` 直接登记。`ObjectCommand` 记录子树身份、父子关系、同级位置和对象表顺序，离场期间持有子树，撤销恢复原节点和持久 ID。离场提升材质绑定修订号，早先发起的换图或拖放不能重新生效。删除后其余节点仍需引用的最后一个材质来源不可移除。角色预设打开 v4 时只使用文件登记的实例。

`Scene::copySubtree` 复制节点和网格槽，独立持有材质覆盖及播放配置，共享基础材质、几何及只读姿态，重新映射动画节点。应用给副本分配新实例 ID，并在原父下追加。复制、移除以完整模型或用户组为单位，跨出来源树的部分模型、程序化预设几何不参与这两项命令。灯雾沿用原命令。

层级面板在递归绘制前处理对象菜单。打开时记录场景世代及选中节点和槽，场景或选择变化时关闭旧菜单。改父选项只用节点身份定位，树中的序号只帮助区分同名对象。操作成功立即同步选择、锁、检查器和选面，展开目标祖先，并要求重置时域历史。

ProjectMeshes 按文档提供的持久槽键保存 `meshes 1`。来源指纹覆盖项目来源版本、内容摘要、导入选项、原始共享关系、CPU 顶点与索引、子网格和各级范围，独立于当前显示顺序。仅有设备资源的旧槽只能核对共享关系、数量及属性格式，不能重算或比对顶点内容。每槽记录可见性、LOD 和几何组号。零代表原始几何，其余组各自记录来源与有序重算，包括按索引元素计的首项、数量、绝对面号或整段标记和重算模式。同组只建一份候选，操作相同的不同副本仍独立。防止短文件放大重放量，读写均限 65536 槽、4096 组、总计 4096 步、估算源副本 256 MiB 和累计遍历 64 Mi 个顶点及索引元素（含各级范围）。这些是输入预算，不代表实际显存或内存峰值。

保存写同目录临时文件，关流后比对字节、复核来源、在 CPU 上重放网格编辑并验证材质段，再重命名替换。Windows 下若已有普通项目文件暂时拒绝替换，只重试最后的改名，最多四次。持续失败时保留旧档、历史和保存点，并清理临时文件。重开只接受相同预设。已有导入模型时复核完整实例集合，空白预设按来源重建并暂时挂接，失败时逆序撤回。设备线程准备完候选几何和贴图后重新核对目标与网格版本，再统一换绑、通知场景并清空历史。失败不发布几何或材质，可能填充资产缓存。文件操作同步执行。

预设名、模型 URI 和来源 ID 严格读取带引号的文本。缺失的模型和材质段直接引用的图片使用只读诊断占位，`ProjectDocument::missingAsset` 保留首个确认缺失的类型与原 URI。无法解码、内容摘要不匹配、结构错误和访问失败不能仅凭一次加载失败视为缺文件。Viewer 打开候选失败后只保留诊断、缺失 URI 与重试路径，原场景、选择和历史继续使用。恢复文件后重试仍须确认离开脏文档、重建独立资产管理器并验证全部字段。不会生成可以覆盖原文件的替代材质或几何。保存阶段单独报告临时写入、回读校验和替换失败，只在同目录替换成功后更新保存点。

`EditHistory` 为每次成功写入分配新的状态标识，撤销及重做按原标识回到对应状态。连续手势合并时更新末端标识，保存点处另起一条命令。裁剪历史时保留首条剩余命令之前的状态标识，分叉与淘汰均不会复用旧身份。文档只在保存文件成功替换或重开内容成功发布后更新保存点。新登记的模型实例独立标记待保存。

灯雾检查器和视口变换共用文档的拖动预览。按下期间只更新同一节点，松开才按修改前后值生成一条命令，Esc 或失去可解释的视口时恢复原值。预览期间拒绝项目读写。渲染后编辑器使用与拾取相同的稳定投影和逻辑坐标绘制灯图标与范围，按视锥裁剪聚光锥、雾盒和球体的线段。灯体命中优先选灯，层级展开后可单独选外观槽。演示模式、镜头重映射和诊断视图不绘制这些辅助线。它们不进入场景颜色、Bloom、阴影或时域历史。宿主在重开有局部雾的场景时启用体积路径和灯光注入。全局雾原本关闭时新增局部介质不附带全局消光。

编辑器把未进入项目格式的节点局部变换与节点可见性变化交给文档。文档保存节点最初的编辑值，全部恢复时清除对应记录。有这类改动时保存会提示当前格式边界，并保护既有文件。网格槽显隐仍作为可保存命令处理。相机、播放控制和临时 morph 权重沿用会话状态。

应用层 ProjectMaterials 接收文档提供的稳定对象槽 ID、材质子资源 ID 和基础值，用 MeshTarget 定位原始槽。共享同一基础材质的预设槽使用最小持久槽键标识该材质。项目材质段 `materials 2` 分别保存原始绑定与现用绑定，沿用 `materials 1` 的共享差异和实例显式项，含同值、null、UV、工作流和着色模型。参数由 schema 的 ID 和类型解析，枚举数字按本版定义。图片路径优先相对资产根目录，外部文件保留绝对路径。内嵌图还保存图片引用。采样设置和摘要随图保存，颜色域取自槽定义。没有可重开来源的贴图不能作为覆盖写出。

读取前须绑定完整目标集合。validate 可检查内容和依赖，restore 复核资产身份后整体替换材质和覆盖并清空旧历史。拒绝未知参数、重复记录、版本或目标不匹配、缺图和变化的贴图摘要。验证和失败可能填充设备图片缓存，不发布任何材质。文件操作由宿主在编辑及异步换图暂停时执行。

宿主每帧轮询一次 ModelLoadQueue，可指定字节与毫秒上限。队列按纹理、网格推进，时间限额阻止发起下一次上传，不能抢占正在执行的设备调用。超大资源允许单独提交并计数。每次轮询记录帧序号、总耗时、提交量、单次超时、未领取任务数、仍持有的暂存有效字节及该帧回收量。Vulkan 每个候选最多一笔纹理提交在途，取消后仍须等它退休，关闭排空时可阻塞。查询异常保留首个错误，后续只轮询回收，设备丢失时立即结束。已失效和查询失败的凭据不再领取。几何沿用设备直接创建。同步调用在同一候选流程中直接完成。CPU 顶点与索引随网格驻留，保留拾取及重编辑数据。场景中的导入实例通过 Mesh::sourceModel 持有完整模型版本，刷新时与来源网格一起切换。没有共享所有者的临时模型仅保留网格引用。releaseUnusedModels 可在设备线程清理无人引用的模型及图片，实例引用仍有效，图片摘要和修订号保留至项目释放。网格存活与退休计数按 MeshResource 对象统计，包含候选，区别于累计发布量和底层显存分配。

`ViewerWindowStatus::uiScale` 是逻辑布局单位到 GLFW 客户区坐标的比例。Windows 宿主在开始界面帧前查询窗口 DPI，查询不可用时按 100% 排版。Application 按该比例换算布局常量，指针和所有面板边界保留在窗口坐标系，`setImage` 再按真实帧缓冲与窗口的比例换算物理边界。缩放变化使旧呈现快照失效。Editor 用同一比例设置页签、分隔条和 Gizmo 热区。窗口宽度不超过 1050 或高度不足 440 个逻辑像素时，临时面板代替常驻停靠区。菜单和分析器入口按退出最大化后的可用尺寸选择显示方式，临时查看不修改常驻布局。字体图集按需重建，超过 200% 放大字形以限制图集尺寸。后端在新图集就绪后替换旧字体纹理。OpenGL 保留已排队绘制的资源引用，Vulkan 在成功获取帧且上一帧围栏完成后销毁旧纹理并重新上传。

Editor 的 `WorkbenchStyle` 统一设置 ImGui 的布局样式和 sRGB 界面颜色。Example 的 `ViewerStyle` 在窗口上下文建立后从系统字体生成图集，资源交给当前 ImGui 上下文及宿主后端管理。资产色卡和材质检查器共用线性到 sRGB 的预览转换，不持有纹理。数值编辑直接写线性参数，选色器只把变化通道解码回线性值，保留其他分量的 HDR 精度。窗口统计使用呈现墙钟，独立于场景播放时钟，挂起时清空。Vulkan 沿用 `ViewerCadence` 每累计至少 0.25 秒发布一次帧率。OpenGL 主循环在交换缓冲后用 `ViewerProfiler` 更新最近 120 个间隔、最近秩百分位和 CPU 分区，帧号独立于项目、抖动和回放 tick。编辑器借用宿主状态，冻结只复制显示样本。恢复、重置和项目切换不会把暂停期间的时间算作一个长帧。

OpenGL 分析器可见时请求下一帧采样。RHI 在绘制命令通过参数检查后计数，按相邻绘制使用的 GL 程序和绘制帧缓冲统计切换。间接命令不读回参数。统计从场景渲染入口到窗口屏幕绘制结束，排除 ImGui。宿主独占 `GraphProfiler`，在上下文存活期间调用 `prepare` 并把它借给 Renderer。帧号从 1 起严格递增，重置后也不复用。切换视口槽位或世代清除待匹配记录。整图和阶段查询与动态分辨率、体积雾查询分开回收，不额外调用动态分辨率反馈。整图覆盖帧图执行，阶段只包围资源转换后的回调。前 64 个进入回调的阶段按执行位置复用查询对象，展示原图登记索引和名称。轮询按帧号关联，整图完成后发布最新样本。失败或缺测阶段留空，未完成的整图记录在八个宿主帧后被覆盖时计入丢弃。分析器与帧图快照均无需计时时释放这组查询。

OpenGL 工作台的帧图页可按需启用快照。宿主在采样帧借给 RenderGraph 一个 `GraphInspection`。图记录裁剪前的依赖、裁剪后的调度与首末使用、实际回调结果和子资源版本。顺序图按声明读写还原依赖，存在前向引用时直接取排序器的边。版本以当帧写入阶段标识，跳过沿用前版，失败写入未定义。GPU 时间仅按宿主帧号、视图槽与世代、阶段编号与名称补入原快照。诊断会增加开销，整图时间可能包含图内复制。

`OpenGLGraphViewer` 保管独立二维预览。Bloom 与阴影按唯一附件名在基级写入成功后、池归还前借用并复制，其他图像取 Renderer 当帧发布的导出。诊断选项仅作用于宿主传入的帧参数副本。切换采样先释放原图，缺失时显示原因。编辑器只借用值数据与控制项，预览沿用非场景呈现的输入限制。冻结后不再抓图，可继续收取原帧计时，显式导出才同步读取视口。

### OpenGL 内存统计（已实现）

Windows Viewer 在分析器内存页可见时，按墙钟每隔至少 0.5 秒采样一次。宿主读进程工作集与私有提交，采集各层的字节快照后交给 Editor。快照不持有资源，不会阻止清理。基准取自按钮所在帧展示的样本，切换项目时清空。进程数字可能包含 CPU 资产、驱动及其他库的分配，不能与下列估算相加。

- Application 的 projectAssetMemory 在设备线程合并 AssetManager 缓存、IBL 源字节、模型和单图队列、当前场景中包含隐藏对象的网格。AssetMemorySurvey 按对象地址去重，来源和编辑版独立统计，仍共享的形变数据只记一次。按有效元素长度计 CPU 顶点、32 位索引、BVH 节点与面号、关节、形变增量、动画时间与值、编码和已解码图像。不含容器预留、材质、场景节点、实例姿态、仅被撤销栈等外部持有的版本和第三方解析器内存。
- ModelLoadQueue 仅在获得完成标记后访问后台移交的数组，未完成的作业只计数量，取消不等于完成。不加锁等待后台，不轮询上传围栏。凭据仍持有的显式上传暂存独立报告；同步上传时驱动内部的暂存未知。
- OpenGLRenderContext 按物理存储所有者登记 StorageCharge。单份顶点缓冲、共享索引、通用缓冲、参数缓冲和纹理各归一类。参数缓冲替换存储只计新容量，纹理按格式、实际 mip、层、深度及采样数累计，D24 估为 4 字节。凭据释放时扣除，峰值自当前上下文创建起累计。逻辑总量不含程序、VAO、查询、ImGui、窗口交换链、驱动对齐、已删除但设备仍在引用的存储，实际驻留显存未知。
- Renderer 提供场景附件、阴影目标、所有视图的场景历史与时域反馈、帧图池借出及空闲的用途明细。体积雾取本帧合成时的网格及有效历史。未用但仍保留的体素纹理仍计入三维纹理总量。用途明细都是设备统计的子集，不再汇总一次。

Editor 的 `WorkspaceDock` 使用 ImGui 拖放和三个分隔条，不持有项目或渲染资源。分隔条热区位于面板内，拖动按起始尺寸与指针位移更新 Application 的区域比例。页签移动在所有区域绘制后统一提交，避免遍历时改写数组或重复绘制。空区域仅在拖动时显示落点。下帧排版应用更新，图像边界变化使上一帧的点击映射失效。

工作区用户文件以 `RenderWorkspace 1` 和当前模式序号开头。编辑、调试、演示各有左、右、下三行，每行保存折叠标志、相对客户区的尺寸比例、活动面板、页签数，以及按顺序排列的面板 ID 和隐藏标志。比例零表示响应式默认值。读取时限制大小、裁剪比例、忽略未知面板、补回缺失面板，重复项或损坏数据令整份配置回退。写入时先关闭同目录临时文件，再替换旧配置。正常关闭保存，自动回放与冒烟测试默认隔离。项目切换保留工作区，清除旧场景材质错误和搜索词，临时侧栏、最大化和演示返回目标不持久化。重启直接恢复演示时，退出后默认进入编辑。带 UI 的宿主在 ImGui 开始帧前记录弹窗与活动控件的按键归属，事件处理后消费 Esc 按下边沿，避免同一次按键既关闭菜单又退出工作区层。演示状态纳入视口快照，保留机位操作，跳过编辑命中与叠加。机位复位使用宿主绑定会话时的相机副本，保留当前相机身份并重置时域历史。

宿主持有独立于项目的 `Workspace`，Application 用稳定的 `WorkspacePanel` 和三组标签记录活动页。Editor 每帧借用 `PanelContext`，在固定区域按面板 ID 绘制并隔离滚动，跨帧只记选择身份和交互状态。层级、场景网格列表和检查器共用节点与稳定网格槽选择。文件对话框和未保存确认由常驻顶栏处理，切页不会中断它们。环境与渲染页编辑帧选项，分析器和帧图读取现有统计。控制台可见时只读日志末尾。

Application 的 `WorkspaceLayout` 用左上原点和半开区间描述工作台。宿主在帧开始时用窗口逻辑尺寸排版，以帧缓冲和逻辑尺寸之比换算图像两端，再相减得到物理显示尺寸。Renderer 由此设置显示目标和投影宽高比，内部场景另按渲染倍率缩放。OpenGL 仅在设定呈现视口时换成左下原点，Vulkan 沿用窗口附件的坐标约定。两端直接绘制显示结果，UI 在全窗叠加，不增加颜色转换。

工作台从资产卡片按下处区分基础材质与原始模型。Editor 以已呈现视口或检查器槽位行判定落点，Application 的 `AssetDrag` 保存来源与目标的场景、稳定网格槽、绑定世代及弱资产身份。松开时 `ProjectDocument::dropAsset` 重新解析，两种类型分别走 `setMeshMaterial` 和新增模型命令。后者复用导入的实例登记与场景挂接，撤销时命令持有子树，重做时归还同一批节点和持久 ID。拖放脏状态由历史保存点决定，普通文件导入保留原登记标记。场景卸下子树时推进材质绑定世代，撤销重做重新挂接后旧拖放和换图请求仍失效。槽显示顺序变动不会改变身份。

`ProjectDocument` 持有 `MaterialPreview`，复用 `EditHistory` 的预览独占期。Editor 在连续控件提供第一次数值时传入有序的稳定材质目标和字段。Application 从原值准备差量和每个实例的候选，全部成功后才发布。预览期间强持有发布实例，外部通过可写接口修改时会分离。每次更新或松手检查槽、绑定版本和实例身份。仍是预览实例时恢复原实例，外部已写入且绑定未变时仅回退仍匹配的预览字段。多选仅支持基础色实例覆盖，以末项主选的原色为零位。取消不截断重做，释放有效变化后才用整组差量记一条命令。共享材质手势保留原资产弱引用，即使选中槽失效也仅回退仍匹配预览值的原字段。

当前实现中，`SelectionItem::transformNode` 单独解析放置目标。选中带骨骼绑定的网格槽，或无槽选择仅挂此类网格的节点时，使用所属模型的播放根。普通节点、无网格骨骼、纯形变目标、灯雾和无槽选择的混合节点保留自身。原始选择继续决定轮廓、材质、显隐和失效校验。视口按主选的放置目标确定轴心与局部轴，锁定检查器按锁定项确定目标。实例根的编辑量位于动画采样矩阵左侧，网格和关节共同继承这层放置。

`ProjectDocument` 持有 `ProjectTransforms`。Editor 捕获起点、世界轴与放置目标原点，Application 在按下时记录每个目标的身份、父链、可选网格版本及起始局部变换。视口先求绕主选的世界增量 D，仅对选择内没有已选祖先的节点求 `inverse(P) D P E`，P 是父世界矩阵，E 是运行时编辑矩阵。局部操作轴由放置目标世界矩阵的 X、Y 正交化得到，Z 由右手系确定。按引擎的 T S Rz Ry Rx 次序以行长提取有符号缩放，验证正交性及重组结果，保留右侧导入或动画矩阵。无法表达的剪切和奇异父变换拒绝整组。检查器单对象局部字段无需转换到世界空间。

变换与灯雾预览互斥并占用同一个 `EditHistory` 的写入权，期间可查询历史，不能提交其他命令、增删灯雾或改变游标。世界变换在提交前再次验证父世界矩阵、层级与槽可见性。预览只改现场。取消恢复仍属于手势的字段，释放先回到原值再通过 `EditHistory` 一次执行。执行和撤销先验证所有对象并准备普通节点的脏标记，再整组发布。灯和雾仍归 `ProjectLighting` 持久化，单灯检查器继续使用其预览接口。普通变换和显隐写入节点段，未登记的修改和未结束的预览拒绝保存。Viewer 在文档预览期间暂缓轮询导入结果，不让异步挂接改变起拖场景或历史。

Application 的 `WorkbenchSelection` 使用场景实例、节点 ID 和可选网格槽标识选择与检查器锁定。一个节点只计一次，末项为主选，Shift 按可见层级深度优先展开，Ctrl 切换成员。每次交互和历史变更后重查目标，缺槽不会改选同节点的另一槽。Editor 另存主选面的拓扑、级别与范围。锁定槽是主选时同步其最新检查范围，切换主选后锁定槽独立校验选面。框选从按下前集合开始，用按下时的逻辑图像区、可见区和稳定投影测试节点自身的世界包围盒中心，不读遮挡深度。点灯和无网格雾分别用节点原点与局部单位包围盒。OpenGL 工作台的 F 和聚焦按钮由宿主在绘制后共用同一构图动作，按物理宽高比与可见子树包围球计算相机位置，成功后收起覆盖图像的临时面板，下一帧重置时域历史。选择、锁定和聚焦都不修改项目。

OpenGL 工作台在 NewFrame 后采集一次 `WorkbenchInput`。Example 额外保留同一轮轮询中的失焦边沿和 NewFrame 前已由控件占用的 Esc。Application 的 `routeWorkbench` 根据这些信息、上一呈现、飞行和编辑捕获返回一份动作。弹窗与失焦先取消手势，捕获中的编辑器或相机优先于当前悬停位置，文本与活动控件阻止新手势。相机只消费分配给视口的滚轮。布局命令后重新核对画面，Editor 在模拟前处理拾取、工具和灯雾预览，撤销与重做快捷键复用按钮的历史入口。灯雾预览中断时恢复原值，左键仍按住时不重启。无界面宿主继续直接读取 GLFW。

`ViewerWindowInput` 记录成功交换后的 `PresentedViewport`，包括未抖动相机、场景与视图身份、渲染时的网格修订号、图像矩形和实际内容。两端都在帧获取与交互前轮询导入。ProjectDocument 成功挂接模型后推进场景的网格修订号；若新几何还没呈现，旧快照立即失效。Vulkan 的 `present()` 返回是否已接受呈现，过期交换链不发布可交互快照。下一帧模拟前，Editor 用上一张可用画面的逻辑局部坐标调用 `screenRay`，Gizmo 同样使用图像原点和尺寸。尺寸、场景、视图或相机身份不匹配，画面缺失或坐标重映射时拒绝拾取。窄窗临时面板覆盖 image 左部，投影仍使用整幅图像，叠加裁剪和新手势命中共用未遮挡的 visible 区域。面板捕获、弹窗和图像外点击不能发起视口操作。无 UI 时使用整个窗口。

OpenGL 工作台和 Vulkan Viewer 共用 Example 的 `ViewerSession`。会话持有场景、文档、相机、输入意图的求值状态、模型导入和换图会话，并借用同设备线程的 AssetManager。窗口适配器收集输入和单调时钟取样，保留设备、窗口和绘制提交。会话直接创建预设场景，累计进入模拟的帧间隔，将秒数用于帧选项并逐帧推进场景播放器。窗口不可绘制或未获取 Vulkan 帧时丢弃上一个时刻，恢复首帧的间隔为零。播放器暂停仅冻结该实例。

模型和换图共用项目队列。普通载入重读源和依赖，身份、路径、内容版本与共享图片均匹配时复用已发布的模型，并推进图片修订号。MaterialAsset::imported 保留发布时的只读材质及原图引用。核对图片使用这份导入值，当前材质改图或清空不会使普通请求丢失编辑。显式重导始终重新构建几何。EditorUI 回传选中的文件路径或取消、重试意图。会话在渲染前轮询，核对场景世代和消费者、修订号后经文档将就绪模型挂到根节点。关闭会话时取消换图、停止模型队列并排空完成事件，再由宿主释放渲染和设备资源。运行时项目切换界面仍在规划中。

当前同步入口先在 CPU 上构造 `ModelImport`。每个模型独立使用 Assimp importer，保留文件上下文解析 OBJ/MTL、glTF 外部缓冲和相对图片。压缩内嵌图片在解析期间深拷贝。解析器销毁后，图片按源解码为紧排 RGBA，材质索引、槽位和颜色空间决定上传时的绑定。同源图在 CPU 只解码一次，sRGB 和线性纹理分别缓存。随库 stb 的错误状态为共享数据，普通图和 HDR 解码与错误复制采用同一把锁，锁外进行文件读取和设备操作。

AssetManager 在设备所有者线程消费候选。缺失或不可解码的图片保留诊断，继续尝试同槽的备用来源，均不可用时沿用无贴图材质。已解码图片上传失败或必需网格上传失败时放弃整批候选。分配失败属于可重试错误，不发布缺图降级模型。每次重导入为当前身份领取设备线程的全局递增修订号。共享贴图发布前再次比对摘要与修订号，同内容复用已发布对象，旧请求遇到已更新的不同内容时整体作废。设备线程可用 `cancelModelImport` 使正在准备的同身份候选失效。最后一次上传结束后再次比对修订号，仍有效才发布模型和新贴图缓存。失败的候选资源随本次导入释放，重试仍可复用此前成功发布的贴图。Scene 实例化已准备的 ModelAsset，节点保留相应资源引用。

`MeshRange` 以索引元素为单位，起点与长度均为三的倍数。未指定时使用完整索引缓冲，显式空段或非法范围不进入队列。Mesh 可单独隐藏。直接提交的 RenderInstance 应提供包住该段的局部包围盒。前向、透明、深度、速度和阴影读取同一范围，统计按实际段长计算。场景前姿态和局部阴影缓存按值比较范围与 geometryRevision。同资源改内容时须推进版本，直接提交的宿主另负责丢弃旧姿态并在编辑时重置时域历史。

MeshAsset 可声明多个 MeshPrimitive。每段的稳定 ID 在同一网格内唯一，材质槽按名称引用 materials，允许共用。每级 MeshLevel 记录索引范围、有效三角形的局部包围盒及退化面数。空段与全退化段没有有效包围盒。Scene 每段创建一个 Mesh，默认选第 0 级，selectLod 在范围有效时同时更新索引段与包围盒。未声明段时沿用整网格和原有材质，当前 Assimp 导入走这条路径。

MeshAsset 的 CPU 索引保持 32 位，GPU 默认使用 UInt32，可指定 UInt16。上传检查有限位置、顶点引用及目标位宽，成功后按实际格式统计字节。三角化后仍有点、线或其他非三角形面的模型会被拒绝，避免把多个面拼成错误三角形。

### 精确拾取与回归入口

应用命令 editMeshBasis 可按单个绝对面号或当前整段，选择仅当前槽副本或本场景使用该几何版本的全部槽，包含隐藏槽。MeshTarget 以原始来源、场景、节点、槽、子网格与材质槽定位，与材质命令共用。发布、撤销和重做先检查整批目标、级别、范围及预期版本。Mesh::source 保留原始来源，geometryAsset() 返回当前版本。编辑版不覆盖模型缓存，重导遇到编辑版时保留并提示。新挂接的模型从原始来源开始。

AssetManager::editMesh 在设备线程对只读版本的副本重建包围盒、各级统计和 BVH，再顺序重算法线或 UV0 切线并记录操作。操作不改变位置与索引。选中有效面的顶点只累积当前段内邻面，按几何面积加权，并保持正交切线和镜像手性。单独重算法线时沿用原有效基底的手性，旧基底缺失或退化时依据副切线的投影，投影也退化时使用正手性。新启用的属性在整条顶点流中初始化，已启用属性只上传实际变更的连续顶点段。退化面不参与计算，切线选区没有可用 UV 或法线相消时拒绝。多步回放净值未变但中途有改动时保留独立 CPU 版本，共用原始 GPU 几何。

导入在 CPU 阶段调用 `MeshAsset::rebuildGeometry`，验证几何并建立局部 BVH。它按三角形重心分割，只保存层次包围盒与原始面号，索引和顶点由同一版 MeshAsset 持有。发布后的几何只读，修改须在候选副本上重建。编辑命令切换几何时更新槽的 geometryRevision，影响该槽的前姿态与局部阴影。场景整批成功后递增 meshEditRevision，每个视图下次渲染时独立停止使用修改前的时域图像，失败不递增。Viewer 程序化几何通过 `AssetManager::loadProceduralMesh` 按调用方的唯一键共享 CPU 与 GPU 版本，名称与材质留在实例。没有 CPU 几何的直接提交仍能绘制，不参与场景拾取。

`Scene::pickFace` 用实际呈现的稳定 CameraView，从左上角视口坐标构造近裁剪面射线。屏幕入口排除越界坐标和远裁剪面外的命中，通用世界射线不限制长度。斜面相交先按未归一化面积求射线参数，零距离和同距仅按双精度舍入量级处理。`pickRay` 跳过隐藏网格和不可逆变换。用世界矩阵的逆分别变换点与方向，在局部包围盒内遍历 BVH。按双面几何相交，不采样透明度，跳过退化面，结果包含稳定槽号、整个索引缓冲内的绝对面号与重心坐标。跨对象使用世界距离，同距依次按节点、槽、面号选择。

`Scene::pickViewport` 和 `pickObject` 对普通网格沿用面查询，对形变网格按当前索引范围与姿态求世界空间保守包围盒，覆盖 morph、蒙皮和实例变换的单精度舍入，再参与同一次世界距离排序。包围盒命中只用于选择节点与槽，面号和重心坐标无效。精确面查询跳过形变网格。

| 场景 | 正常 Viewer | 离屏或自动验证 | 共用内容 |
| --- | --- | --- | --- |
| 程序化材质球 | --pbr-grid-demo | pbr_grid_parity | addViewerPbrGrid 创建的十个球、共享几何和相机位置，测试另用定量环境贴图 |
| 动态遮挡与细线 | --taa-demo | taau_parity | ViewerTemporalDemo 初始化及 setTick，每 240 步重复相同的移动面板位置 |
| 导入模型 | 工作台 Load Model | material_pipeline、backend_render_parity | 导入、场景实例、实际帧视图和屏幕拾取 |
| 几何边界 | 视口选择与可见性 | mesh_picking、render_graph | 局部包围盒、变换、视锥和拾取；测试以世界三角形和八角变换作参考 |

模型导入阶段同时为每个 `MeshAsset` 计算局部轴对齐包围盒。运行时可通过 `localBounds.transformed(worldMatrix)` 得到世界空间 AABB，为 RenderItem、视锥裁剪、透明排序和包围盒调试提供统一数据来源。

## 5. Transform 原理

模型文件节点矩阵与运行时 TRS 是两类数据：

- `GetSourceLocalMatrix()` 读取 DCC/FBX/glTF 层级保存的局部矩阵。
- 用 `setLocalPosition`、`setLocalRotation`、`setLocalScale` 编辑实例。读取时分别调用 `localPosition()`、`localRotation()`、`localScale()`。

```text
LocalMatrix = T × S × Rz × Ry × Rx × SourceLocalMatrix
WorldMatrix = ParentWorldMatrix × LocalMatrix
```

这样不会丢失 FBX/glTF 节点预旋转、缩放或坐标变换，同时仍能移动和缩放场景实例。Scene 更新时遍历节点，对有局部写入、刚挂载、换父或祖先刚更新的节点重算世界矩阵，隐藏后代同样更新。调用 `updateWorldTransforms()` 可得到实际重算数；`worldMatrix()` 读取上次更新结果。将 Transform 赋给另一节点只复制局部姿态，目标在其父级下重新计算。

## 6. 材质与 PBR

`Material` 是纯数据对象，支持 base color、normal、metallic、roughness、combined metallic-roughness、AO、emissive、specular、reflection、height，以及颜色、透明度和折射率等因子。

glTF 导入按源材质索引分别读取线性 `emissiveFactor` 和 `KHR_materials_emissive_strength.emissiveStrength`，缺省为黑色和 1。材质参数表用 `emissive` 和 `emissiveStrength` 分别跟踪颜色和非负倍率。编辑器按用途排列同一份参数表，项目分别记录共享差异和显式实例覆盖。MaterialSystem 绑定时相乘一次，着色器收到线性 HDR 值。自发光贴图仍由片元着色器采样，场景 HDR 和自发光遮罩共用该结果。自发光表面不会自动生成照亮周围物体的场景光源。

`MaterialAsset` 通过 `ShaderHandle` 指向 Shader 资源，但不持有 OpenGL program。渲染链路为：

```text
MeshRenderer
  -> MaterialAsset::shader
  -> ShaderLibrary::get(handle)
  -> 设置相机、灯光、阴影、IBL 等 pass 参数
  -> MaterialSystem::bindResolvedMaterial()
  -> 本帧 RenderContext::drawIndexed(Geometry, ...)
```

`MaterialAsset` 是共享导入资产。场景网格在首次编辑时创建 `MaterialInstance`，只持有基础引用和稀疏覆盖。旧代码中直接写 `instance.material` 的位置应改为 `instance.overrides.set`，定义见 Assets/MaterialSchema.h。Mesh::resolvedMaterial 按值返回有效材质。编辑和提交由宿主串行执行。

构建渲染队列时，每个基础资产、实例和可用 UV 集组合只解析一次，透明分类、阴影和可见绘制共享本视图不可变的有效值。直接提交优先使用显式基础资产，缺省时使用实例的基础引用。下次构建才反映后续编辑。快照共享纹理资源，不复制像素。

内置 Lit 的金属粗糙度模型可叠加一层无色清漆。glTF 导入按源材质索引读取 `KHR_materials_clearcoat` 的强度和粗糙度标量，进入同一份材质定义、编辑记录与项目覆盖。缺省强度为 0。清漆使用未扰动的几何插值法线，按强度与视角菲涅耳的乘积混合。直射和 IBL 的清漆瓣不重复计算菲涅耳，底层光照和自发光按剩余权重衰减。SSR 仅替换底层镜面，清漆仍取环境探针。清漆专用贴图尚未接入，导入给出警告并保留标量。

资产层的 `materialSchema()` 用稳定字符串 ID 对应可编辑的材质成员。名称与 ShaderHandle 属于资产元数据。默认值取自 Material，数值范围用于编辑校验，颜色参数为线性 RGB，贴图域指示源图解码方式。`ShadingModel::Toon` 由 MaterialSystem 解析为内置前向变体，仍复用网格形变、基础色、透明度、法线和阴影输入。环境漫反射和边缘光每个表面只算一次。方向和局部灯使用同一分阶函数，按阴影可见性向暗色过渡；Toon 不提供探针镜面替换项。

`Toon` 的 ramp 使用线性纹理中心行的 RGB 分量分别插值暗色和亮色，有 ramp 时由纹理定义明暗过渡，着色器使用屏幕导数给出的分数覆盖区间对中心行做近似盒式积分。面部遮罩以 R 通道 0.5 为中性，使用独立坐标以调整分阶输入。在材质检查器切换到 Toon 即可编辑。项目沿用稳定材质字段和纹理引用，保存共享值和单实例覆盖。

Toon 轮廓支持不透明与遮罩材质，在检查器设置颜色与 0 至 8 显示像素宽度，零值关闭。MeshRenderer 在不透明前向阶段将几何法线和轮廓参数与颜色同时写入。没有轮廓输出的程序关闭相应附件写入。边缘播种比较捕获表面与最终量化深度，剔除后来被更近表面覆盖的样本。边缘阶段以相对视深差与视空间法线夹角找线，HDR 合成前按显示比例膨胀，再按设备深度遮住远处的线。轮廓随 HDR 进入现有后处理和时域路径。描线使用单采样场景深度及四个可独立写入的颜色附件。场景透明队列在描线之后绘制，工作台选中高亮另行叠加。

`MaterialOverrides` 按 ID 保存显式值，空贴图与缺项不同。旧完整材质可按与当时基础材质的差异迁移，或保留原有全部参数，贴图按同一进程中的资源引用比较。旧数据无法区分有意写入的同值与未编辑项。可将转换结果赋给实例的 overrides，应用层材质段可读写合法覆盖。差异迁移、命令历史与项目基础值比较共用引擎材质参数表的 `sameMaterialValue`。同一分量的两个 NaN 视为相同，其他分量的变化仍会保留。新输入和文件中的显式值仍须通过有效性校验。材质名称不参与恢复。

### 应用层编辑命令

`src/Application` 的 editing 库只依赖 engine。每份应用文档持有一个 `EditHistory`，由宿主线程串行执行。每批编辑占一项，最多保留最近 256 项。历史可能持有旧贴图，关闭文档时应在图形设备销毁前清空。成功的新编辑丢弃重做分支，失败保留游标。目标失效后操作会被拒绝，换项目或整体更换资产版本时由宿主清空历史。

`SceneNode::swapMeshes` 仅改变显示顺序，删除槽后重新挂入副本会分配新槽号。选择、命令与异步操作都按槽号重新定位。v1 与 v2 文件按实例化时的原始槽号绑定，不记录显示顺序。

`Scene::pickViewport` 保留命中节点、网格槽和可用的三角面信息。静态与动画模型在实例化时标记来源根，复制子树保留该标记。`WorkbenchSelection` 在普通视口点选、范围选择与框选时取最近的模型实例根，框选按根去重。独立网格、光源和雾保留原目标。按 Alt、启用拾取面、通过层级或材质槽定位时使用精确目标。Editor 只在启用「拾取面」时记录静态三角面。父节点的材质列表按场景树枚举槽，以节点与槽 ID 定位原绑定，编辑仍由材质检查器决定作用域。Scene::visibleWorldBounds 读取同步后的世界矩阵，返回所选槽或可见子树的世界包围盒。形变选框和对象拾取共用该计算，按当前索引范围覆盖设备舍入。几何版本与索引范围一致时复用参与计算的顶点索引。无 morph 的网格只需一次处理位置与关节输入完全相同的顶点。槽内最近一次结果还匹配世界矩阵、实际调色板及形变权重，直接编辑关节也会反映在查询中。静态槽沿用已发布的局部包围盒，精确拾取继续使用 BVH。MeshInspector 提示形变对象按当前包围盒选择，并关闭形变网格的选面控件。面号与来源、槽、LOD 及范围一起复核。MeshInspector 只持有控件状态和弱引用，按选择范围提交显示、隔离、切换级别、换基础材质与几何重算命令。显示和隔离不修改节点的可见性。换材质保留目标实例覆盖，原始基础资产在换走后仍由该槽持有，主动重导会保留已换绑的槽。每次换绑、撤销或重做都会更新绑定世代，选图到交付期间若世代变化则丢弃旧结果。

`MaterialTarget` 捕获场景、节点、槽号、子网格 ID、材质槽、材质子资源键及来源网格和当前基础资产的弱引用。仅切换 LOD 不会使目标失效，替换来源版本会使旧命令与延迟结果失效。两种模式都重新查找发起编辑的网格。共享模式写该资产，影响列表按本场景引用该版本的节点去重，包含隐藏节点。其他场景若共享同一资产也会看到修改。实例模式只写目标槽。匿名和程序化资产可在会话内编辑，不能用空键跨版本匹配。

`editMaterial` 先校验全批参数，再记录涉及项的旧值、新值和覆盖状态。撤销和重做检查涉及项是否仍符合预期，保留其他参数的独立变化。实例命令只为目标槽发布新的覆盖集合，复制网格不会连带改动。复核旧浮点状态时，同一位置的两个 NaN 视为相同，其他分量独立比较。恢复旧值复用已捕获数据，允许原样放回超出新输入范围的旧参数。OpenGL 宿主在场景生命周期内持有历史。EditorUI 借用它，MaterialInspector 按工作流及模型显示参数并提交修改。连续手势只在同一目标、同一参数且前后状态衔接时合并。每次生效均在下一帧直接用场景渲染结果预览并重置运动历史。宿主持有 MaterialTextures，从打开文件选择器起固定目标与槽位，选图后和设备交付时复核场景、网格槽、材质版本、参数适用性、原贴图和显式覆盖状态。切换选择不会重定向请求。按 schema 选择颜色域，ORM 一次写入两个槽并共用一条撤销命令。修改采样时从资产管理器查询图源并核对摘要，渲染前轮询并提交命令。工作台通过 ProjectDocument 的文件入口保存和恢复材质。

九个内置贴图槽各有一项 `MaterialUV`，与图片引用分开继承。坐标先缩放，再绕原点按弧度逆时针旋转，最后平移。向场景已有对象提交非默认 UV 时检查实际上传的属性，共享操作检查本场景内所有继承该项的网格。提交阶段再按几何属性核对，RenderStats::missingUVs 提供世界、节点、网格槽和贴图槽诊断（无对象键时记录提交序号）。新增缺失项写入日志。缺 UV1 时只在该布局的快照中关闭对应贴图，缺 UV0 时沿用旧网格的零坐标再做变换。保留原数据，重导恢复通道即可恢复采样。法线仍需原有切线能力，更换坐标集、旋转或镜像时在片元阶段按实际坐标重建切线基。遮罩投影与前向采样共用坐标函数，局部阴影缓存额外比较遮罩 UV。

### 当前材质导入与绑定契约

- 外部图片按 Windows 绝对词法路径管理图源。图源统一裁决内容摘要和修订号，内容更新时整体替换各颜色域和采样变体，旧实例继续持有原图。内嵌图片键包含完整模型路径和图片引用，避免同目录 GLB 的 `*0` 串图。大小写和符号链接别名尚未合并。
- 图片加载失败返回不可用结果；AssetManager 不缓存失败项。`Material::has*Map()` 检查资源有效性，不能用失败黑图开启通道。
- BaseColor、Emissive、旧式 Specular 图片使用 sRGB storage，硬件解码与过滤；Normal、Metallic、Roughness、AO 保持 Linear。Shader 不重复 gamma 解码。
- 通道固定槽位：BaseColor=2、Normal=3、Specular=4、Reflection=5、Metallic=6、Roughness=7、CombinedMR=8、AO=9、Emissive=10、Height=11；缺图解绑并更新 sampler/hasMap。Shadow=1，IBL=12/13/14（禁用时仍初始化 sampler）。
- glTF 的 UNKNOWN[0] MR 与 DIFFUSE[1] BaseColor 别名只用于 glTF；不再因 UNKNOWN 或多张 Diffuse 推断其他格式的 PBR 工作流。旧 HEIGHT/AMBIENT 不自动解释成 Normal/Reflection；本版 Assimp 的 glTF LIGHTMAP 按其格式约定读取为 AO。
- 读取基础色、自发光、透明度和 double-sided，glTF 保留 Opaque/Mask/Blend；Auto 仅用于旧材质/人工编辑。Mask 在 Forward 和 Shadow 使用相同 alpha cutoff；Blend 关闭深度写入并使用 straight-alpha over，不生成二值阴影。
- Renderer 根据材质设置剔除和混合，并根据世界矩阵设置镜像网格的正面绕序。即使关闭剔除，OpenGL 后端也更新绕序，以便双面 Shader 正确判断正反面。法线贴图仅在 Mesh 具有 UV 与切线基时启用。
- 内置 PBR 用 `diffuseMap` 采样基础色。MaterialSystem 继续为自定义 Technique 绑定 `baseTexture` 别名和 Height 槽。内置 PBR 的高度贴图效果仍待设计。
- Renderer 通过 MaterialSystem 从最终 MaterialInstance/MaterialAsset 和 Mesh 能力计算 ShaderHandle，法线变体随实例贴图增删变化；ShaderLibrary 的 get/getPass 都使用 Handle 宏，额外宏合并去重。导入阶段记录的宏不是实例渲染的唯一依据。
- 每次模型导入按图源共享解码，按源、颜色域、放大缩小过滤、mip 过滤、U 和 V 寻址区分设备纹理。导入支持重复、镜像重复和边缘钳制。SamplerInfo 的 V 未指定时跟随 U，W 仍与 U 一致。
- 网格导入 schema2 保留 UV0、UV1，清单 AssetId 不变，派生模型键随导入版本更新。MeshVertex 末尾新增两个浮点分量，原有位置 0–4 不变，第二套坐标使用位置 5。MeshResource::hasUV 查询上传时启用的属性。内置着色器支持按贴图选择 UV0 或 UV1。导入器按贴图读取 UV0 或 UV1 和采样设置，解码成功并选定槽位来源后写入坐标集。超出范围的坐标集和 Assimp 报告的非恒等变换会记录警告并跳过该图。随库 Assimp 不返回 KHR_texture_transform，导入器从同一份 glTF 2.0 或 GLB 2.0 快照补读该扩展。随库导入器按引用重排且忽略未引用材质，因此在解析副本的材质名中临时附加源索引。关联变换后移除前缀，原名可能截断时拒绝发布。同图源的主图与回退图独立保留至坐标校验和解码结束。GLB 在解析前检查块边界，无 BIN 时通过同目录虚拟 glTF 入口读取 JSON，保留原路径和版本。未接入的功能包括未压缩内嵌图片、蒙皮与标准 glTF specular-glossiness 扩展。旧 Phong→PBR 仍是近似转换。

实现说明、兼容性变化和回归方式见 [MATERIAL_PIPELINE.md](MATERIAL_PIPELINE.md)。

### Shader Technique、Pass 与 Variant

运行时 Shader 源码位于 `resources/shaders/`，旧内嵌 Shader 定义已移除。`ShaderLibrary` 使用三层资源模型：

```text
ShaderHandle：Technique 名称 + Variant Defines
    -> ShaderTechniqueDesc
        -> Forward / Shadow / Debug ShaderPassDesc
            -> vertex / fragment / geometry 外置文件
                -> Program Cache
```

- Technique 表示一类渲染能力，例如 `engine/default-lit`、`engine/depth-only`。
- Pass 表示同一 Technique 在不同渲染阶段使用的 program，例如 Forward、Shadow、Debug。
- Variant 使用排序后的宏集合参与 program key；当前 `MATERIAL_NORMAL_MAP` 已作为真实材质变体接入。
- 相同 Technique、Pass 和宏集合共享同一 Shader 对象，MaterialAsset 只保存 ShaderHandle。ShaderLibrary 负责文件、变体与重载调度，通过 RenderContext 创建 RHI Shader。OpenGL 后端负责程序编译、绑定、按名 uniform 和原生句柄生命周期。
- `ShaderFrameParameters` 和 `ShaderObjectParameters` 传递投影、视图、光空间矩阵、相机位置和每个对象的世界矩阵。材质参数与贴图槽由 MaterialSystem 绑定。Vulkan 用 shaderc 将共享 GLSL 编译成 SPIR-V，并通过 SPIRV-Cross 反射命名参数及采样器布局。每次绘制在本帧的 uniform 缓冲区和描述符池中保存当前绑定。

图形 `Shader` 在链接成功后发布 `ShaderProgramLayout`。`View`、`Material` 和 `Draw` 是显式 uniform 块名，分别标记视图、材质和逐物参数。布局公布成员在块中的字节偏移、数组与矩阵步长、采样器和顶点输入。后端提供实际分配大小和绑定位置。OpenGL 4.2 的采样器不提供单独阶段信息，Vulkan 反射提供其 SPIR-V 阶段。签名用于同一后端的布局比较，代码替换成功且反射相同时签名保持。布局视图借用自当前程序，成功热重载后重新获取，失败保留上一版。旧命名 setter 仍是现有 technique 的正常绑定路径。[OpenGL 程序反射](https://wikis.khronos.org/opengl/Program_Introspection) · [SPIRV-Cross 反射接口](https://github.com/KhronosGroup/SPIRV-Cross/wiki/Reflection-API-user-guide)

VertexAttribute 默认采用 Float32，保留原有一至四分量布局。MeshVertex 的位置 6 和 7 由 hasSkin 成对启用，分别按四个无符号 16 位关节索引和四个除以 255 的 8 位权重读取，原有 0–5 偏移不变。骨骼和动画数据由 ModelImporter 导入，顶点布局只描述关节索引与权重的读取方式。MeshResource::layout 返回随资源存活的实际属性列表。两端检查步长、偏移、分量数、格式、自然对齐及位置唯一性，绘制时核对反射。浮点可使用缺省属性，整数必须提供，直接绘制失配抛出 invalid_argument，间接绘制返回 false。Vulkan 管线键包含实际步长、属性位置、绑定、格式和偏移。

布局记录采样器数组每个元素的初始绑定和顶点属性的实际位置占用。程序替换阶段两端仅接受浮点和 uvec4 输入。Vulkan 为数组元素和矩阵列分别生成顶点属性绑定，拒绝非零组件偏移。[Vulkan 顶点输入规范](https://docs.vulkan.org/spec/latest/chapters/fxvertex.html)

Vulkan 图形管线缓存属于已编译程序。键使用反射布局与着色阶段，以及实际提交的顶点布局、图元、附件格式、采样数、光栅、深度和混合状态。未使用的顶点属性、无效附件和关闭混合后的因子不增加管线条目。热重载后新程序从空管线缓存和新描述符布局开始，录制或在途命令使用的旧对象随帧栅栏退休。默认光照 technique 声明刚体速度不使用法线贴图变体，前向着色和法线粗糙度仍按实际法线贴图选择程序。

RenderQueueBuilder 按已解析的材质共享视图内的只读快照。每份快照分别解析支持和不支持法线贴图的 ShaderHandle，形变项在独立副本上追加宏。队列项通过 `shaderSelection` 持有只读变体，通过 `shader()` 读取，手工构造且未指定时返回空句柄。场景、阴影和表面阶段共享已选变体与材质资源。基础资产、可用 UV 集与完整稀疏覆盖相同的实例可以共享本视图的不可变快照。纹理按对象身份比较，显式空贴图与未覆盖分开。各实例保留自己的编辑身份与原绘制排序，只有相邻且满足实例化条件的项才合批。OpenGL 标准刚体阴影关闭遮罩采样后，允许相同网格和范围的不同颜色材质共享深度绘制。仍逐项检查绕序、双面和光视锥，材质颜色与前向宏不影响此时的深度程序。遮罩、形变和未知程序保留各自的绑定与绘制约束。源材质和 technique 的编辑从下一次建队列生效。Vulkan 在同一帧的缓冲区按设备对齐分配逐物 uniform 区间，全部绑定可发布后才推进游标，帧栅栏完成后重置。

默认光照 technique 使用 View、Material、Draw 参数块，View 和 Draw 由顶点与片元着色器共用 include。Renderer 继续按名设置参数，Vulkan 从 SPIR-V 偏移写入每次绘制的独立区间，OpenGL 从已链接块偏移暂存参数，在 RHI 绘制入口按设备对齐上传并绑定区间。OpenGL 在开始新视图或扩容时替换驱动存储，前面已录制的绘制继续引用先前提交的值。场景、阴影和表面阶段在连续使用同一程序和材质时复用材质设置，每次绘制仍更新其逐物数据。

OpenGL 的参数块记录上次成功上传的存储代次与偏移。同一程序的块内容未变且代次相同时复用只读区间。新视图或扩容时全量重传，失败不发布新偏移。OpenGL 参数块绑定只在原生绘制期间生效，随后恢复宿主的 UBO 槽位和通用绑定。直接绘制的上传错误由现有阶段错误检查报告，间接绘制通过返回值报告。

Vulkan 图形描述符缓存由编译完成的程序持有。键按照反射绑定顺序记录实际采样器和图像视图，描述符写入后在同一帧内保持不变。逐次绘制的参数区间通过动态 UBO 偏移选择。程序重载和帧描述符池重置都会使缓存失效，已提交的描述符和资源由现有帧栅栏保护。动态 UBO 数量超过设备上限时沿用逐绘制描述符和固定 UBO 偏移。

深度测试关闭时归一化深度写入，MIN 和 MAX 混合分别归一化 RGB 与 Alpha 的源和目标因子。两种归一化直接作用于创建管线的参数，缓存键使用相同的状态。[Vulkan 深度规则](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineDepthStencilStateCreateInfo.html) · [Vulkan 混合规则](https://docs.vulkan.org/refpages/latest/refpages/source/VkBlendOp.html)

IBL 烘焙、灯光调试和后处理通过严格的 Pass 查询获取指定程序。材质仍可在它的 Forward Pass 不可用时回退到默认光照程序。缺失的后处理程序跳过该阶段，返回最后一个有效颜色目标。

图形着色器查询按技术名、阶段和排序去重后的宏构造程序键。技术名和宏中的 `#`、`+` 和反斜杠均转义，避免表达式与多条宏混用。配对检查借用本次解析得到的程序记录，以最近成功编译的源码为准。

ShaderLibrary 在交给 RHI 之前展开图形各阶段与 Compute 源码的 `#include "相对路径"`，从引用它的文件解析相对路径。源编号与原始文件行号用于定位跨文件编译错误。GLSL 编译器继续处理宏、条件分支和 include guard，文件依赖按源码中出现的字面路径收集。子文件的块注释和条件指令在文件内闭合。文件内容不满足边界、活动路径成环或文件无法读取时，编译日志给出位置和依赖链。

Renderer 约每 500 ms 触发 ShaderLibrary 检查已尝试编译的入口及传递依赖。同一次轮询共享文件时间戳采样，已编译的变体只在其依赖变化时重新编译，手动 `Reload Shaders` 可强制重试。缺失路径也参与检查，首次失败后补齐文件即可恢复。图形着色器在候选编译并链接成功后替换后端程序，保留 Shader 对象地址。Compute 在创建成功后发布新管线快照，已借出的快照继续有效。失败时保留上一版。

PBR 使用 metallic-roughness 工作流：GGX NDF、Smith/Schlick-GGX Geometry、Schlick Fresnel。默认前向着色使用方向光，以及按提交顺序取用的最多 8 个有限范围点光源和 8 个聚光灯。着色器分别计算直接光、环境漫反射、环境镜面和自发光，再合成线性 HDR。环境光来自 irradiance diffuse、prefiltered specular 和 BRDF LUT，环境不可用时使用材质环境色作为漫反射。材质 AO 仍乘到两项环境光。glTF combined texture 按 G=roughness、B=metallic 读取，旧式 shininess 会近似转换为 roughness。

SSAO 默认关闭。开启后 MeshRenderer 复用不透明法线粗糙度阶段，并保留它在同一抖动网格的设备深度。半分网格向上取整，取每个 2×2 区域最近表面作代表，用逆投影重建视空间位置。横纵两轴各取视深更接近中心的一侧重建几何法线，缺少有效切线时返回无遮挡。八个方位各取三个距离，用几何平面上方的样本和世界半径衰减估计遮蔽，法线贴图产生的偏转不改变面对共面样本的判断。全分辨率双边上采样按深度、着色法线及像素距离取权，缺少相容样本时返回无遮挡。两个可见度附件为 R8，`1` 为无遮挡。成功绑定后仅衰减不透明环境漫反射，材质 AO 保持原来的乘法。透明材质仍使用自己的前向光照、场景深度与原有时域响应。

内置 PBR 的单采样帧可请求 SSAO 或 GTAO。GTAO 复用几何法线和半分辨率网格，以视线为轴在四个切片的正反两侧各取四个深度样本。先排除接收几何平面附近的共面样本，再把取整后的样本方向投影到积分切片。最近的遮挡方向限制各侧可见角度，世界半径处平滑回到无遮挡角。将几何法线投影到切片，求可见角度内的余弦加权积分，再以相同离散切片的无遮挡积分归一化。该模式复用 SSAO 的双边重建和环境漫反射合成，当前使用场景深度与固定空间采样。GTAO 时间累积属于可选后续项。[Jimenez 等，第 4.1 节的地平线积分](https://www.activision.com/cdn/research/Practical_Real_Time_Strategies_for_Accurate_Indirect_Occlusion_NEW%20VERSION_COLOR.pdf#page=4)

GTAO 程序不可用时尝试 SSAO。当前帧存在不支持该合成的自定义不透明着色、深度或法线不可用、效果阶段失败时继续原照明。`RenderedFrame::ambientOcclusion`、`ambientOcclusionHalf` 和 `appliedScreenSpaceAo` 随成功应用的帧返回，后者给出实际算法。可见度纹理可与同帧法线或设备深度对照，借用期与 HDR 相同。导出法线和 AO 复用一次表面绘制。

MeshRenderer 从 Scene 或宿主提交的局部光生成连续记录，包含世界空间数据、光强、衰减、聚光锥和图集瓦片。现行的固定前向数组和阴影规划读取同一快照。超出固定数组的记录保留在该帧的连续序列中，帧诊断报告实际截去的点光、聚光数。零强度点光仍保留旧数组位置，关闭的聚光不占位置。

点光和聚光默认使用旧的无量纲强度及衰减系数。`setIntensityCandela()` 按一世界单位等于一米解释光强，聚光使用锥轴方向的光强，两者均需有限作用距离。Renderer 把平方反比表示为衰减系数 `(0,0,1)`，与旧系数共用 `max(C+L*d+Q*d²,0.001)` 分母和平方的四次距离淡出。调用 `setAttenuation()` 恢复旧模式，后续强度沿用该模式的单位。旧点光仍允许不投影的无限作用距离。连续记录满足 std430 布局，现阶段仍通过原有具名均匀变量绑定。

局部灯的 GPU 分簇构建读取上述连续记录及实际透视投影。每个 32 像素瓦片覆盖 24 个对数深度段。构建依次计算每簇候选数、扫描区间前缀和、填写连续索引，输出区间与请求、写入、溢出计数。ShaderLibrary 按最近成功编译的展开源码配对建表变体；只有同一份源码的变体才提交建表。诊断依赖填表成功。聚光灯在范围包围球之外按光锥裁剪。

场景阶段在 OpenGL 4.3 及以上和具备相应能力的 Vulkan 中，为内建前向程序选择匹配的分簇变体。ShaderLibrary 从实际展开的 include 验证 Compute 与片元共享的缓冲布局。共享布局显式采用列主序，与 CPU 上传的视图矩阵一致。Renderer 按反射最小字节数核对实际绑定。图按当前帧的可选存储缓冲区间提供参数、灯记录、簇区间和索引。填表或片元缓冲转换失败时回到固定数组。建表无法调度时，图集也恢复固定灯的预算计划。片元按场景像素和正向视距查询列表，透明片元也查自己的深度。列表覆盖近平面至远平面，为后续体积注入保留相同的输入。Renderer 借用本帧图提供的诊断缓冲，宿主提交后才可同步读取。

## 7. IBL 原理

帧输入提供可选 HDR 路径，Viewer 将默认环境设置在 Scene 中。AssetManager 保存最近读取的 HDR 内容及最多四份环境烘焙，IBLSystem 负责烘焙并在场景绘制时借用输出。环境键核对 HDR 原始字节、输入及各级输出的采样配置，以及三段烘焙程序的实际版本。路径仅用于定位文件。文件大小和修改时间用于避免逐帧重读；原地替换若保留两项元数据，本次进程仍会使用已有快照，直到该快照被换出。BRDF LUT 的键只包含自己的目标配置及积分程序版本，因而可跨不同 HDR 共享。

GPU 烘焙结果可在同一录制批次使用，后续批次须确认命令提交成功才会复用。烘焙绘制失败后结束已开启的阶段，失败的输出不进入 GPU 缓存。空路径和无法加载的环境显式清空 IBL 采样槽，保留材质环境光。确定性的解码失败跟随源文件快照，文件更新后重新解码；GPU 上传或绘制失败仍可重试。不同 Renderer 共享同一个 AssetManager 时可以命中同一份环境输出。

`IBLSystem` 从 equirectangular HDR 生成：

1. Environment cubemap。
2. Irradiance map：环境漫反射低频卷积。
3. Prefiltered environment map：按 roughness 生成镜面反射 mip。
4. BRDF LUT：预积分视角、粗糙度与微表面 BRDF。

运行时 Shader 通过预计算纹理近似环境积分，避免逐像素执行高成本采样。

## 8. RHI 纹理与 RenderTarget

### 当前纹理与几何契约

- `AssetManager` 解码普通图片为 RGBA8，以路径或模型内嵌图片身份和颜色空间缓存。底色等颜色贴图使用 `RGBA8_SRGB`，线性材质数据使用 `RGBA8_UNorm`。同一图片按两种格式加载会得到两个资源。
- `RenderContext::createTexture2D` 接收尺寸、格式、组合用途和采样参数。若提供初始数据，上传跨度覆盖每行像素，行距可以包含填充。调用返回前后端已接收像素，解码缓冲区随后释放。失败返回空，带资源身份的诊断保留在日志。
- RHI 返回独占资源。AssetManager 转为共享引用供材质使用，Renderer 通过 RenderTarget 持有场景与方向光阴影附件。`bindTexture2D(slot, texture)` 接收同一上下文产生的采样资源。OpenGL 将空引用绑定为 0，材质的 `has*Map` 仍逐次绘制更新。
- RenderTarget 的场景色、Bloom 和深度纹理携带附件与采样用途，目前使用 mip 0。创建和 resize 先分配整组候选附件并验证 FBO，再发布。失败时保留原目标。resize 成功会替换纹理对象，借用附件的调试 FBO 会重新绑定。场景目标 resize 失败时，Renderer 继续以之前的有效尺寸产生帧。
- `prepareFramebuffer` 验证整个附件集合，不清屏，并恢复调用方的读写绑定。已准备的 FBO 固定附件身份。`beginRendering` 返回失败时，Pass 跳过绘制。Shadow 和 Scene 的写入状态随 RenderGraph 执行更新，供后续 Pass 判断本帧资源是否可读。
- OpenGL 后端在纹理分配前单独记录上下文的遗留错误，分配后的错误用于判断本次操作结果。
- `createTexture` 在同一资源接口上支持二维纹理和立方体。附件可选择 mip 和层，Pass 可指定绘制区域和清除或保留动作。IBL 使用该接口渲染环境图、辐照度、预滤波 mip 以及 BRDF LUT。AssetManager 负责解码 HDR 源图。
- `Geometry` 由 RHI 独占管理顶点与索引存储。顶点布局的 stride 和偏移使用字节，索引类型支持 UInt16 和 UInt32。`draw` 与 `drawIndexed` 接收资源与元素范围。OpenGL 的 VAO 只存在于 OpenGL 后端。
- 设备线程调用 RenderContext::cloneGeometry 创建独立的顶点版本。索引保持只读共享，顶点布局可以启用预留字段，步长不变且须为四字节的倍数。调用方按顶点序号合并相邻或重叠区间并提供连续的整顶点数据，指针借用到返回。两个后端只从主机写入这些区间，由设备复制其余内容，旧版本仍可继续使用。Vulkan 提交复制时等本次围栏并为绘制及下一次复制建立内存依赖。每版仍需一个完整的顶点缓冲。

### 原问题

升级前，`MeshRenderer` 和 `PostProcessRenderer` 分别维护裸 `Texture2D*`、`FrameBufferInfo`、attachment 构造、resize 列表和 destructor delete 列表。增加一个 pass 必须在多处同步修改；Bloom viewport 又从全局窗口尺寸推导，可能与实际 mip 纹理不一致。

### 新结构

`RenderTargetDesc` 描述 debug name、宽高、颜色 attachment 和可选 depth/stencil attachment。每个 attachment 可以指定格式、Sampler 和 clear 参数。

`RenderTarget` 负责：

- 通过 `RenderContext` 创建 attachment。
- 用 `std::unique_ptr<Texture2D>` 表达独占所有权。
- 构建供 RHI 使用的 `FrameBufferInfo` 非拥有视图。
- 统一 resize 全部 attachment。
- 提供实际 width/height、color/depth texture 查询。
- 禁止复制，避免 GPU 资源所有权被隐式复制。

### 改造结果

- 主 HDR color + depth/stencil 合并为 `sceneTarget_`。
- Bloom 默认用单采样自发光遮罩生成半尺寸第一层，显式选择 `BloomSource::SceneHighlights` 时，第一层改读场景 HDR，在四个源纹素采样位置提取曝光前高亮。MeshRenderer 通过 `ScenePassOutput::hdr` 与 `emissiveMask` 交付两张单采样纹理的图句柄。多采样场景先 resolve 两个附件，后处理声明对所选句柄的读取；图执行时检查生产者是否成功写入。每级宽高减半向下取整、各轴至少 1，首次达到 1×1 或完成 5 级时停止。L 层需要 L 次降采样、L−1 次升采样和一次全尺寸 HDR 合成。只有一层时直接合成该层。旧降采样和重建核沿用目标宽高倒数和边缘钳制。
- Radial、Afterimage ping-pong、Cartoon、Ripple 统一管理。
- Ripple 默认沿用原 UV 波纹。应用可在 `RenderFrameOptions::pixelRipple` 启用像素模式，提供左下原点中心 UV、起始秒数、波长、速度、最大半径与振幅。Renderer 从本帧时钟计算已到达的半径和按波长取余的相位。shader 在输入纹理的像素坐标中计算径向正弦位移、线性半径衰减和前沿，最后换回 UV 并钳制到边缘。中心一像素内按距离连续减弱方向向量，避免奇点。起始时刻之前或速度为零时波前停在中心，零振幅保留输入 RGBA。
- 删除十余个裸纹理字段和手写 delete。
- Bloom viewport 与 texel size 直接读取对应 RenderTarget 实际尺寸。
- `Renderer` 显式注入 `RenderContext&` 给子 Renderer，减少新代码对 singleton 的依赖。

## 9. C++ 知识点

### RAII 与智能指针

- RenderTarget 和 RenderGraph 分别用 `unique_ptr` 独占附件和 Pass。
- 模型、材质、贴图和几何资源使用 `shared_ptr` 表达缓存、实例和帧数据的共享。
- 父节点、拾取结果、当前帧的灯光以及 RHI 附件中的纹理指针均为借用。跨帧观察场景节点可保存 ID，并向当前 Scene 重新查询。
- OpenGL Viewer 的 Context、AssetManager、Renderer、Scene 和 Editor 由函数作用域管理，GLFW 窗口由带自定义销毁函数的 `unique_ptr` 管理。OpenGL 资源在窗口上下文仍有效时释放，窗口回调的用户数据在 Renderer 销毁前清除。

### 依赖注入

`Renderer(RenderContext&, AssetManager&)` 等构造函数使用引用表达“依赖必须存在且不由本对象拥有”，比到处访问 singleton 更易测试，也为多图形后端保留入口。

### Asset 与 Instance 分离

资产保存可缓存、可共享的导入数据。SceneNode、Mesh 和 Transform 保存实例状态，多个模型实例可复用同一几何与基础材质。

### 模板与多态

`RenderGraph::addPass` 持有回调和纹理访问声明。回调通过捕获保存执行数据，并返回 Pass 结果。

## 10. 当前仍存在的问题

1. 提取前仍会访问整棵树以寻找脏节点，干净节点复用其世界矩阵。
2. Vulkan 当前使用单图形队列和单在飞帧。工作台使用同一 ImGui 界面，由各自的 Viewer 宿主提交。
3. Technique 当前由 C++ 注册文件路径，JSON/YAML 资产描述仍在规划中。
4. RenderGraph 跟踪纹理 mip、层和导入缓冲区的字节区间。跨资源内存别名和多队列调度仍在规划中。
5. 方向光阴影已使用相机单区拟合或三至四级 CSM，支持颜色诊断、世界纹素偏置和三档滤波。聚光灯透视阴影和点光六面阴影共用局部图集，并按瓦片复用已提交的深度内容。
6. glTF alpha mode 和 double-sided 已接入。网格可导入两套 UV，内置材质支持逐槽坐标变换。glTF 已支持贴图坐标集选择与 KHR_texture_transform。ModelImporter 已读取骨骼和动画通道，transmission 导入待接入。
7. RenderFrameOptions 与 VolumeProfile 已提供后处理设置和分组覆盖，效果顺序由渲染路径决定。
8. 已支持帧和指定阶段的 GPU 时间戳，资源池估算不代表进程总显存占用。
9. CMake 仍使用全局 include 和 GLOB，CTest 已覆盖材质链路 GPU 回归以及拾取、帧图、材质编辑等 CPU 测试。

## 11. 后续规划与阶段状态

### 多后端路线

OpenGL 和 Vulkan 1.3 均已接入同一个 Renderer。Example 通过 `--backend` 选择后端。几何、附件、管线状态、Shader 参数与 IBL 烘焙均经 RHI 提交。

1. **几何与附件。** MeshResource 持有共享 Geometry。多个渲染 Pass 使用 RHI 的附件视图、绘制范围和深度偏移。调试绘制只写场景颜色，复用深度且保持 Bloom mask。
2. **Vulkan 设备与坐标约定。** 当前使用 Vulkan 1.3 动态渲染和 Synchronization2。保留 CameraView 的投影、视锥与拾取约定，由 Vulkan 后端将顶点深度映射到 `[0, 1]`。中间图像保留引擎的 UV 方向，最终呈现适配窗口的 Y 方向。
3. **RenderGraph 与资源释放。** 阴影、场景、resolve、后处理和显示 Pass 在 RenderGraph 声明纹理用途。Vulkan 按子资源计算布局和同步，Viewer 通过 RHI 将最终显示颜色交给窗口呈现。在飞帧引用的资源延后到 fence 完成后释放，交换链呈现按图像持有完成信号量。
4. **后续范围。** Vulkan 编辑器界面、多在飞帧、跨队列同步、buffer 子资源与跨目标内存别名仍可独立推进。

### 已有能力与功能规划

- P0（已完成）：`MeshResource` 和 GPU 资源缓存，多实例共享同一后端的 Geometry。
- P1（已完成）：引入 Bounds，移除实例 CPU 几何副本，并构建 `RenderItem`、视锥裁剪和按 pipeline/material 排序的渲染队列。
- P2（已完成）：Shader 外置，增加 Technique/ShaderPass、宏变体与安全热重载。
- P3（基础路径已完成）：RenderGraph 支持纹理子资源与用途、OpenGL 顺序提交和 Vulkan barrier。Bloom 和无历史的屏幕效果使用临时目标。buffer 子资源、内存别名及多队列调度仍在规划中。
- 显示处理已支持手动曝光、Tone Mapping 和可选 FXAA。
- 场景 MSAA 已支持双后端 1×、2×、4× 档位协商以及 HDR 和 Bloom mask resolve。
- TAA 为规划能力，需要投影抖动、运动矢量、深度与独立历史，场景交互继续使用稳定投影。
- 场景照明已支持半分辨率 SSAO、GTAO 和按深度、法线的双边上采样。
- 曝光阶段已支持按视口适应的 HDR 测光和手动回退。其他规划包括 CSM、glTF skin/alpha/transmission 和 GPU profiler。

## 12. RenderTarget 迁移阶段的历史验证

- CMake 重新配置成功，新 RenderTarget 源文件进入 engine target。
- Debug 与 Release 构建通过。
- 默认场景持续运行 8 秒，无 Shader、Framebuffer 或高优先级 OpenGL 错误。
- Bloom 完整链路持续运行 8 秒，14 个运行时 framebuffer 正常创建。
- 非标准尺寸 `1919 × 1009` 和 `800 × 600` 连续 resize 通过。
- 临时测试代码已恢复，Example 默认仍使用 Origin 效果。

## 13. MeshResource 验收补充

- 同一 `cat_mask.fbx` 创建两个场景实例：首次实例化约 `16.6 ms`，缓存实例化约 `0.35 ms`。
- 日志确认：`Model cache hit`、`resources=1`、`uploads=1`。
- GPU buffer 统计：`vertices=5469`、`indices=30864`、`gpuBufferBytes=429720`。
- Example 退出顺序已调整为先释放 Scene/Renderer/AssetManager 与所有 OpenGL 资源，再销毁 GLFW Window/Context。
- 优雅关闭窗口测试返回码为 `0`，日志输出 `RenderEngine shutdown.`。

## 14. Bounds 与 RenderQueue 阶段验收

- `MeshAsset` 在 Assimp 导入阶段生成局部 AABB；正常场景 Mesh 实例不再复制 CPU 顶点和索引。
- `RenderQueueBuilder` 使用 `localBounds.transformed(worldMatrix)` 生成世界 AABB，并通过相机 ViewProjection 六平面执行裁剪。
- 两个 `cat_mask.fbx` 实例中一个位于视锥外时，统计为 `submitted=2`、`visible=1`、`culled=1`。
- 可见实例统计为 10288 个三角形；两个实例仍只上传一份 MeshResource，第二次加载命中 Model cache。
- 阴影队列保留两个 caster，避免相机视锥外对象向画面内投影时错误丢失阴影。
- 不透明和阴影队列分别按着色器名称与宏列表的字典序、材质身份和网格首次出现的顺序编制数字键。不透明同键按距离从近到远，阴影忽略相机距离，透明只按距离从远到近绘制并关闭深度写入。提交序号保证平局稳定，排序结束后按索引重排完整记录。每次建队列重新计算这些键，前一视图的数量只用于估算容量。
- 没有主方向光时，场景 pass 仍继续执行 IBL、点光源和 Emissive 渲染。
- Debug/Release 构建及默认场景 8 秒运行通过，未出现 Shader、Framebuffer 或高优先级 OpenGL 错误。

## 15. Shader System 阶段验收

- PBR、DepthOnly、LightDebug、Screen、IBL 与全部后处理 Shader 已统一迁移到 `resources/shaders/`。
- 启动日志确认所有 Technique/Pass 从外置文件成功创建 program，默认场景运行 8 秒无 Shader/FBO/高优先级 OpenGL 错误。
- 修改 `light_debug.frag` 后自动热重载成功；写入非法 GLSL 时编译错误直接输出，进程继续运行并保持上一版 program。
- 修复文件后再次自动热重载成功，验证失败回退与恢复链路完整。
- 同一份非法 GLSL 等待 3 秒只记录 1 次失败，不会每 500ms 重复编译刷日志。
- `ShaderHandle::defines` 参与 Variant 缓存；自动加载 `backpack.obj` 时成功创建 `engine/default-lit#forward+MATERIAL_NORMAL_MAP` 独立 program。
- 项目介绍 PPT 已覆盖更新为 17 页，Shader System、诊断、路线图和结论页通过中文编码与布局检查。

## 16. Editor/UI 与第三方依赖阶段

当前 `editor_ui` 只在宿主提供的 ImGui 帧内构造面板、文件选择器和绘制数据。Example 的 `viewer_ui_window` 持有 ImGui 上下文和 GLFW 输入桥，`viewer_ui_gl` 与 `viewer_ui_vk` 分别持有 OpenGL3 和 Vulkan 后端。关闭时，先排空会话导入，再销毁 UI GPU 资源和窗口输入桥，最后释放渲染器、设备和窗口。

Vulkan 宿主从 RHI 借用实际交换链格式、图像数和活动颜色渲染段的命令缓冲。场景在第一段绘制，缺显示资源时该段清屏。随后在渲染段外构造面板和执行编辑，允许打开项目时上传贴图及生成 mip。界面绘制在加载现有窗口颜色的后一段执行，两段共用一次提交。ImGui 单独持有可释放的描述符池与字体资源，交换链的格式或图像数改变后在前帧退休的边界重建 GPU 后端，保留窗口输入连接。普通窗口附件接受 sRGB 码值，sRGB 附件上的 UI 顶点色先转线性再由附件编码。

两个窗口宿主持有相同的 VSync 与帧率上限请求，向工作台提供实际窗口和帧缓冲尺寸。Vulkan 在下一次获取前执行模式变更。开启 VSync 使用 FIFO，关闭时优先 Immediate，其次 Mailbox，最终回退 FIFO，界面显示实际选用的模式。OpenGL 显示用户请求的交换间隔。Windows 宿主在上下文激活后先通过 GLFW 设置间隔。若请求 1 而 WGL 返回 0，且扩展支持设置和查询，宿主先停用 GLFW 等待再请求驱动间隔 1，无法确认时恢复原 GLFW 请求。该处理仅发生在启动和切换同步设置时。限帧按真实帧耗时补足剩余时间，获取、渲染和提交中的等待均计入。会话的确定性回放时钟独立于该等待。

Vulkan 的窗口读回诊断在创建交换链时协商传输读取能力。它在 UI 绘制结束后、呈现布局转换前复制实际窗口图像，等待设备结束写入后返回保持呈现编码的 RGB8。呈现结果与记录复制的帧绑定，后续帧不改变延迟读回结果。读取失败或该帧呈现过期时不交付图像。普通窗口和工作台控件烟测沿用原用途。独立颜色诊断在表面能力不足时明确报告未覆盖。

真实窗口恢复回归对两个 GLFW Viewer 分别请求两次最小化，宿主观察到图标化后恢复并改变客户区尺寸。恢复首帧沿用挂起前场景时间，并核对 OpenGL 已提交的交换间隔请求及 Vulkan 按表面能力选出的呈现模式。Vulkan 可在重建前请求表面允许的最小图像数。回归单独报告图像数是否实际改变及窗口颜色是否可读回，表面能力不足时仍验证恢复和工作台提交。

Viewer 场景注册表为两端提供稳定的命令行 ID、旧项目预设键和内置模型来源。预设搭建及固定 tick 的场景采样归 ViewerSession，后端宿主负责呈现和窗口像素读回。角色初始模型以固定持久 ID 进入文档基线，材质覆盖随这个实例跨进程重开。Editor 只接收初始选择并继续管理后续交互。

ViewerProjects 在单一设备线程上持有当前项目的 AssetManager、Renderer 和 ViewerSession。工作台发出带场景世代的动作，宿主在获取窗口帧之前处理。打开与切换先创建独立候选，完整恢复成功后才发布新的项目和空历史。旧项目保留到宿主结束指针捕获、取消并排空旧上传后释放。保存失败、取消或候选加载失败均保留当前场景及其历史。旧 `viewer-0` 文件可经候选槽验证选择对应的旧宿主场景。

OpenGL 和 Vulkan 共用 GLFW 相机输入。每次项目发布把窗口回调指向新会话，切换时持续按下的右键须先松开。相机、播放进度与窗口尺寸属于会话状态。

可注册全屏效果由每个 Renderer 的 DisplayRenderer 管理。线性 HDR 镜头阶段位于内建 HDR 后处理及景深之后、色调映射之前，线性显示阶段位于内建显示抗锯齿和镜头之后、显示编码之前。各阶段按优先级和登记顺序追加图资源。业务提供着色技术、常量和采样声明，由引擎完成图依赖、纹理绑定和绘制。登记及建图时根据程序反射验证参数完整性，确保复用着色技术的效果各自写入完整状态。每个效果成功写入的目标加入当前颜色候选列表，未写入时当前帧继续使用前一级颜色。

```text
example
 ├── engine_opengl
 ├── editor_ui → imgui、ImGuiFileDialog、editing
 ├── viewer_ui_gl → viewer_ui_window → imgui、GLFW
 └── viewer_ui_vk → viewer_ui_window、engine_vulkan（BUILD_VULKAN）
```

- `src/Example` 显式声明 Viewer 和宿主桥的源文件，官方 ImGui backend 统一从 `src/3rdparty/imgui/backends` 编译。
- `src/Editor/EditorUI.*` 负责模型和贴图选择、渲染统计、Shader 热重载入口及后处理控制。
- `Engine` 通过 `target_link_libraries(... PUBLIC ...)` 声明 Assimp、stb_image、GLAD 等静态库依赖，最终应用不再重复手工列出底层库。
- 为当前平铺式 GLFW 头文件增加 `<GLFW/glfw3.h>` 兼容转发头，以匹配官方 backend 的标准 include 方式。

这样调整的原因是隔离运行时引擎和开发期工具：未来可以构建不带 ImGui 的纯 Runtime，同时编辑器面板不会继续侵入 `Example/main.cpp`。

## 17. RenderGraph 的资源和执行契约

每个 Pass 声明资源的 `Read`、`Write` 或 `ReadWrite` 访问。阴影、场景及灯光标记的声明读取 framebuffer 附件的实际 mip、层和加载动作。Clear 写入该子资源。Load 保留原内容，颜色或可写深度需要读写，仅用于测试的深度只读。深度清屏本身即写入，即使后续绘制关闭深度写入。

缓冲区由调用方持有，用 `importBuffer` 在每张图中登记。重复导入同一缓冲区共用句柄，初始有效内容取范围的并集，重叠范围的前序访问必须一致。阶段声明的非零字节范围和导入范围共同决定分段，图沿用子资源的版本排序和裁剪。阶段只借用其声明允许的范围。成功写入更新区段来源，失败写入使重叠区段失效并保留同步所需的访问记录，跳过阶段保留旧内容与访问记录。`HostRead` 为提交后同步读回准备屏障。图按最终执行顺序校验，拒绝在该声明之后覆盖重叠字节。

纹理的 `StorageRead`、`StorageWrite` 和 `StorageReadWrite` 沿用 mip 与层的内容跟踪。计算阶段通过回调借用已经准备的单 mip 视图。图形采样阶段继续声明 `ShaderSample`，使用完整可采样视图。

图自建的瞬态 framebuffer 按附件描述登记加载依赖。写入带 Load 的颜色或深度时，图要求该附件在本次执行中已有内容，例如先由 resolve 写入。池里上次使用留下的像素不能满足这个依赖。Clear 本身会写入，声明只读访问一个待清除的深度附件会使图校验失败。

颜色和深度附件默认 Store。声明 Discard 时，Pass 结束后该 mip/层的内容在图中失效，包括只读测试后丢弃的深度。Skipped 保留旧内容。图按整个子资源保守跟踪，部分渲染区域也适用这一边界。Vulkan 使用 DONT_CARE storeOp；OpenGL 4.3 及以上在区间失效入口可用时提示驱动丢弃渲染区域，否则允许底层保留字节。业务不能读取已丢弃内容。池重用目标时刷新动作。 图自建附件的简写访问继承 framebuffer 描述中的保存动作；显式声明与该描述冲突时，图在分配和执行前报错。外部附件可由访问工厂从当前 framebuffer 读取保存动作。

RenderGraph 在分配临时目标和录制命令前验证整张图。句柄仅在创建它的图的当前帧有效。同一纹理在本图内多次导入共用一个句柄和写入状态。已经分配的临时附件再次导入时保留原句柄，其可读性仍取决于本次执行的写入。只有外部纹理可声明已有初始内容。`importInitializedTexture` 可指定已有内容的 mip 和层范围（计数零表示到末尾），重复声明取并集。旧 `importTexture(..., true)` 声明整张纹理。每次执行从这些初始内容开始；当帧写出状态仍由实际 Pass 结果决定。`createTransientFramebuffer` 接受 framebuffer 描述，按槽号返回各颜色纹理句柄，并为启用的深度附件返回独立句柄。支持仅深度目标。每张附件独立检查读写范围、用途和写出状态；同一 framebuffer 只从 RenderTargetPool 借用一次，各附件都能定位这个目标。旧 `createTransientRenderTarget` 入口继续返回颜色附件 0。图统计中的临时资源数按纹理计数，临时分配数按成功借出的 framebuffer 计数。

建图时得到的 `RenderGraphFramebufferViews::framebuffer` 标识整组绘制附件。Bloom、瞬态镜头与显示 Pass 用 `framebufferTarget` 借用绘制目标，用颜色纹理句柄声明图访问及候选输出。建图尚未分配目标时查询返回空，按输出执行的内部目标归还后，framebuffer 和所属纹理查询也返回空。清图后整帧的旧句柄失效。按纹理句柄查所属目标的旧入口仍可用。

```text
Pass A --write--> scene.color --read--> Pass B
Pass C --write--> shadow.depth --read--> scenePass
```

- 必需读取需要覆盖范围内的所有 mip 和层均可用，外部历史纹理可显式标记为已初始化。`sampleIfWritten()` 仅在完整采样视图已由本次图执行写入时准备该输入。可选输入未就绪或采样转换失败时，消费者可通过 `RenderGraphPassInputs` 选择当前 Pass 已准备好的回退输入。转换失败仅影响本次采样，帧级写入记录仍可用于 HDR 输出或后续 Pass。
- `ShaderSample` 声明必须覆盖整张纹理的采样视图，默认范围和显式完整范围均可用。附件访问仍可声明局部 mip 和层。局部采样需先由 RHI 提供匹配的视图及绑定接口。
- Pass 返回 `Success` 时统一发布全部声明的输出。返回 `Skipped` 表示附件内容未改变，返回 `Failed` 使声明的写入范围失效。阴影、场景深度、HDR、Bloom mask 和成组 resolve 均遵守这套规则。
- 场景 HDR 与自发光遮罩属于持久场景目标。Bloom 的半尺寸首层、后续降采样、重建及合成输出，以及 Radial、Cartoon、Ripple 的输出均为临时资源。当前帧保留 Graph 的借用，使调用方可以消费最终 HDR 输出。
- Radial 对线性 HDR 颜色做归一化加权采样，原像素占总权重的一半。高亮经过显示阶段的 Tone Mapping 后才进入显示范围。
- 两后端共用 `RenderFrameOptions::radialBlur`。选用 Radial 时，`centerUV` 是以视口左下为原点的归一化中心，`strength` 是最远采样点向中心移动的距离比例。渲染器将三个分量分别限制在 [0, 1]，非有限分量采用对应默认值（中心 0.5，强度 0.3）。工作台修改当前选项，Bloom 继续独立控制。默认采样核保留原有十个偏移样本。
- `resolvePostProcess` 是 Renderer 与 Editor 共用的纯函数。旧预设中，未指定 Bloom 开关时只有 None 默认关闭，显式开关优先。仅在开关生效且强度为有限正数时安排 Bloom，随后运行选定的镜头效果。旧 Bloom 预设本身没有镜头阶段。Editor 的 Requested HDR 显示按当前控件请求推导的顺序；图执行时依然按成功写出的附件选择各阶段输入。
- `RadialBlurOptions::pixelFilter` 默认为关闭。启用后，shader 以输入纹理的实际宽、高把中心偏移换算为像素，沿指向中心的线段均匀采样。最大位移为 `min(radius * strength, maxLengthPx)` 乘以两半径间的 smoothstep。半径均非负，外半径小于内半径时按内半径处理；两者相等时使用硬边界。中心、强度和原色权重都在 [0,1] 内，使线段始终在视口内。三个采样档均在原分辨率运行，未识别的档位使用 10 个偏移样本。资源缺失沿用原 Radial 的 HDR 回退路径。
- Afterimage 的 A/B 目标是跨帧历史，由 PostProcessRenderer 持有。当前在相同屏幕坐标下混合本帧和历史的线性 HDR，之后由显示阶段统一进行 Tone Mapping。有效场景尺寸变化时释放旧目标，在启用 Afterimage 时按需成组分配。分配失败时回退到本帧已有的 HDR，保持效果开启可在至少 500 毫秒后重试。尺寸、场景、相机、效果、实际使用的 Bloom 强度、来源或高亮提取参数变化及渲染失败会使历史失效。宿主可以使用 `RenderFrameOptions::resetMotionHistory` 显式标记镜头跳切。旧 C++ 枚举 `PostProcessEffect::MotionBlur` 是 `Afterimage` 的兼容别名，预设整数值保持不变。
- `ShutterBlur` 是基于本帧颜色的线性 HDR 镜头阶段。Renderer 沿用视口的最近成功提交及稳定 UV 速度，取两次提交的时刻差，把 `shutterSeconds` 折算为当前场景网格上的曝光轨迹。居中快门以轨迹一半为半径，像素滑块限制单侧最大距离，采样数含中心且最多 33 个。镜头阶段只读本帧 HDR 候选、深度和刚体速度，不写反馈。取样以视深差和邻点轨迹覆盖加权，透明包围区域保留原色并排除在邻域取样之外。首帧、切镜、时钟未推进、实际为多采样、启用原生 TAA 或本帧发生抖动时沿用 HDR 输入；缺少附件或镜头阶段失败也沿用 HDR 输入。静止表面和清屏背景可在 3×3 邻域内选取最近且运动轨迹覆盖中心的可见前景。遮挡远层仍由视深滤掉。无有效速度的新表面保留当前颜色。场景当前的环境 HDR 用于 IBL，背景显示为清屏色。单层深度仅能使用当前可见表面，超过近邻范围的轮廓扩展待 TileMax/NeighborMax 支持。
- `RenderTargetPool` 按尺寸、颜色与深度格式、采样数、采样器以及 resolve 分配用途匹配资源。清屏值和 debug 名称不参与分配匹配。EditorUI 显示资源数量、Pool 占用和复用次数。
- 当前工作台的 RenderGraph 面板以 MiB 展示池内附件的三个估算值：当前借用量、上次清池以来的同时借用峰值、含空闲缓存的已分配总量。归还只减少当前借用量，清池（例如成功改变渲染尺寸）重置三个值。估算按附件尺寸、格式、mip 和采样数计算，范围仅限池内目标；场景常驻附件、跨帧历史及驱动分配开销另计。
- `RenderGraph::Stats` 和 EditorUI 展示已声明、跳过和失败的 Pass 数量。必需资源不可用、访问声明错误和 RHI 转换失败的日志携带 Pass 名与资源名。
