# Render Engine 架构与实现说明

## 1. 项目定位

项目包含可独立链接的实时渲染引擎 Engine，以及由 Example 和 Editor 组成的模型查看器。Viewer 提供窗口、输入、默认展示场景、模型导入和编辑交互。其他宿主可以链接 `engine`，自行提供图形上下文、场景、相机和呈现方式。宿主须在当前线程绑定对应的 OpenGL 上下文后创建、使用和销毁 GPU 资源，先释放 Renderer、场景资源和 AssetManager，再销毁上下文。仅构建引擎时，配置 CMake 选项 `-DBUILD_VIEWER=OFF -DBUILD_TESTING=OFF`。

技术栈：C++11、OpenGL、GLFW/GLAD、Assimp、GLM、ImGui、CMake。

## 2. 当前实现与分层

```text
Viewer
  ├─ Example：GLFW 窗口与输入、木地板、HDR 与灯光、Tone Mapping
  └─ Editor：模型选择与导入、Inspector、Gizmo、后处理和调试开关

Renderer
  ├─ MeshRenderer：拥有方向光阴影目标、计算光空间矩阵，调度 PBR、灯光调试和 IBL
  ├─ PostProcessRenderer：Bloom 与屏幕后处理
  ├─ RenderGraph：分析资源依赖并执行当前帧 Pass
  ├─ RenderQueueBuilder：把场景对象转换成轻量 RenderItem，执行视锥裁剪与分类
  ├─ RenderQueue：保存 shadow / opaque / transparent 队列并完成排序
  ├─ RenderTarget：拥有 framebuffer attachment 和尺寸
  └─ MaterialSystem：把材质数据绑定到 Shader

Scene
  ├─ GameObject 层级树与 Transform
  ├─ Camera、Light 与阴影配置、可选 HDR 路径
  └─ ModelAsset 生命周期引用

AssetManager
  ├─ 路径解析、Texture2D 缓存、ModelAsset 缓存
  └─ ShaderLibrary

RHI / OpenGL
  ├─ Texture2D 和 Shader 是上层持有的资源接口，格式与上传跨度由描述参数提供
  ├─ RenderContext 负责资源创建、绑定和现有绘制接口
  └─ OpenGLRenderContext 实现 OpenGL 命令
```

职责原则：

- `Scene` 回答“世界里有什么”，不决定用哪个 pass 渲染。
- `Renderer` 回答“这一帧如何渲染”，不拥有场景业务对象。
- `AssetManager` 负责资源定位、加载与复用。
- `MaterialAsset` 描述 Shader 引用和参数，不直接调用 OpenGL。
- `MaterialSystem` 把材质映射为 uniform 与 texture slot。
- `RenderTarget` 负责 attachment 所有权、Framebuffer 描述和 resize。
- `RenderContext` 以显式注入的方式提供 GPU 资源创建和渲染命令。Base 的相机、灯光、Transform 和 Mesh 实例保存场景数据及资源引用；AssetManager 和 ShaderLibrary 通过 RHI 创建资源。
- 方向光在 Scene 内保存方向与阴影配置。Renderer 复用阴影目标，并把同一光空间矩阵传给 Shadow 和 Forward Pass。相机和灯光由 pass 直接使用 CPU 数据。

## 3. 每帧渲染流程

```text
Viewer
  -> 收集输入，提供 RenderFrameOptions
  -> Renderer::render(scene, camera, options)
      -> Scene::updateWorldTransforms()，构建 RenderQueue
      -> 解析场景 HDR 路径，按需准备 IBL
      -> Shadow Pass：方向光 depth-only shadow map
      -> Scene Pass：HDR 场景颜色、深度与材质 Bloom Mask
      -> Light Debug Pass [可选]：读场景深度，叠加到场景颜色
      -> Post Process [可选]
          -> highlight extraction
          -> bloom downsample mip chain
          -> bloom upsample chain
          -> bloom composite
          -> radial / motion / cartoon / ripple
      -> RenderGraph::execute()，返回本帧最终线性 HDR 颜色
  -> screen quad tone mapping + gamma
  -> ImGui -> swap buffers
```

帧选项包含清屏颜色、后处理枚举、时间和灯光标记开关。Renderer 以借用指针返回线性 HDR 颜色。调用方应在下一次 `render`、`resize` 或 Renderer 析构前消费。关闭后处理时返回场景颜色，启用后处理时返回最后一个成功阶段的颜色。仅在场景 Pass 实际写入颜色后返回帧。阴影或后处理失败时，使用可用的直接光照和已有颜色结果。灯光调试默认关闭。开启时使用共享场景颜色与深度的独立 framebuffer，保留附件内容、关闭深度写入，场景、调试和后处理共用同一个 Graph 资源身份。

`renderFrame()` 同时返回 HDR 颜色和这帧实际使用的 `CameraView`。Renderer 根据有效场景目标尺寸生成投影，裁剪、场景绘制和灯光调试共同使用该视图。Viewer 将 HDR 帧铺满窗口 framebuffer，Editor 用对应的 ImGui 逻辑尺寸映射鼠标和叠加绘制。即使 resize 回退到旧宽高比，拾取、选框和 Gizmo 也会跟随实际帧投影。宿主可继续通过 `render()` 仅获取颜色。任一渲染入口都会使上一帧的颜色借用失效。

当前 `RenderGraph` 是轻量的 Pass 与资源图：Pass 可以声明资源读写，执行前会分析写后读、读后写和写后写关系并进行稳定拓扑排序。`RenderGraphResourceHandle` 用于描述 Graph 内资源身份；外部 FBO/目标以非拥有方式导入，临时 RenderTarget 则在编译阶段从 Renderer 持有的 `RenderTargetPool` 借用，帧输出有效期间保留借用，在下一帧、resize 或析构时归还。当前尚未实现跨资源别名、texture/buffer 子资源粒度和 GPU barrier 管理。每帧执行前，`RenderQueueBuilder` 从 Scene 收集渲染数据，生成不依赖场景树结构的 `RenderItem` 快照；各 pass 只消费对应队列。

```text
Scene / GameObject
  -> RenderQueueBuilder
      -> local Bounds × world matrix
      -> camera frustum culling
      -> shadowCasters / opaqueItems / transparentItems
      -> pipeline / material / mesh 排序
  -> Shadow Pass / Forward PBR Pass
```

不透明队列按 Shader、Material、MeshResource 和距离排序，减少状态切换；透明队列按相机距离从远到近绘制，并在透明阶段关闭深度写入。阴影 caster 暂时不按相机视锥裁剪，因为相机视野外物体仍可能向画面内投影，后续应改成按方向光阴影视锥裁剪。

## 4. 模型、场景与资源流程

```text
Scene::createModel(path, assets)
  -> AssetManager::loadModelAsset(path)
      -> 路径规范化与 model cache
      -> Model::loadAsset()
          -> Assimp importer
          -> ModelNodeAsset：节点矩阵与层级
          -> MeshAsset：CPU 顶点/索引与材质引用
          -> MaterialAsset：ShaderHandle、参数与共享贴图
          -> Texture cache / GLB embedded image
  -> Model::instantiate(asset)
      -> GameObject / Mesh 运行时树
      -> AssetManager 创建或复用 MeshResource
      -> Mesh 实例引用共享 VAO/VBO/IBO
      -> Transform 保存导入节点矩阵
  -> Scene::attach 接收子树所有权
  -> Scene 保存 ModelAsset shared_ptr
```

同一路径模型不会重复 Assimp 导入，同一路径贴图不会重复创建 `Texture2D`。模型首次加载时，`AssetManager` 为每个 `MeshAsset` 创建并缓存 `MeshResource`；后续实例化只共享 VAO/VBO/IBO，Transform 和 Material 仍属于实例或资产数据。CPU 顶点/索引只保存在共享的 `MeshAsset` 中，场景 `Mesh` 实例不再复制整份几何，只保存局部 `Bounds`、材质引用和 GPU 资源引用。

Viewer 创建的默认地板经同一个 `Scene::attach` 入树。Example 用 `MeshAsset` 描述几何，经 AssetManager 创建 `MeshResource` 并加载 sRGB 木纹。换图时 Editor 将成功加载的贴图应用到地板的 `MaterialInstance`。

`Scene::attach` 接收脱离场景的子树。`Scene::reparent` 拒绝跨场景节点和循环关系，保留节点的局部矩阵。`Scene::detach` 把子树所有权交回调用方。渲染队列和拾取直接遍历 Scene 树上的网格，拾取前会刷新世界矩阵。

模型导入的调用方显式提供 AssetManager。`Model` 通过它解析并加载外部和压缩内嵌图片，`AssetManager` 为资产准备共享几何与贴图。实例化消费已准备的资源，场景节点持有共享引用。旧的无 AssetManager 模型与纹理构造入口已移除。导入期间新加载的贴图和新上传的网格由本次导入持有，全部必需网格成功后才发布模型和贴图缓存。重试仍可复用此前成功发布的共享贴图。

模型导入阶段同时为每个 `MeshAsset` 计算局部轴对齐包围盒。运行时可通过 `localBounds.transformed(worldMatrix)` 得到世界空间 AABB，为 RenderItem、视锥裁剪、透明排序和包围盒调试提供统一数据来源。

## 5. Transform 原理

模型文件节点矩阵与运行时 TRS 是两类数据：

- `m_SourceLocalMatrix`：DCC/FBX/glTF 层级保存的局部矩阵。
- `localPosition/localRotation/localScale`：运行时对实例的附加编辑。

```text
LocalMatrix = RuntimeTRS × SourceLocalMatrix
WorldMatrix = ParentWorldMatrix × LocalMatrix
```

这样不会丢失 FBX/glTF 节点预旋转、缩放或坐标变换，同时仍能移动和缩放场景实例。

## 6. 材质与 PBR

`Material` 是纯数据对象，支持 base color、normal、metallic、roughness、combined metallic-roughness、AO、emissive、specular、reflection、height，以及颜色、透明度和折射率等因子。

`MaterialAsset` 通过 `ShaderHandle` 指向 Shader 资源，但不持有 OpenGL program。渲染链路为：

```text
MeshRenderer
  -> MaterialAsset::shader
  -> ShaderLibrary::get(handle)
  -> 设置相机、灯光、阴影、IBL 等 pass 参数
  -> MaterialSystem::bindMaterialAsset()
  -> Mesh::draw()
```

`MaterialAsset` 是共享导入资产，场景 `Mesh` 只在用户编辑时按需创建 `MaterialInstance`。实例复制基础参数并覆盖该 Mesh 的最终渲染数据，`MaterialSystem` 优先绑定实例数据；因此编辑一个实例不会污染其他模型实例。当前覆盖范围是颜色、metallic、roughness 和 opacity，贴图覆盖与序列化仍在规划中。

### 当前材质导入与绑定契约

- 外部图片缓存键为 Windows 绝对词法路径加 sRGB/Linear；内嵌图片键包含完整模型路径和图片引用，避免同目录 GLB 的 `*0` 串图。大小写和符号链接别名尚未合并。
- 图片加载失败返回不可用结果；AssetManager 不缓存失败项。`Material::has*Map()` 检查资源有效性，不能用失败黑图开启通道。
- BaseColor、Emissive、旧式 Specular 图片使用 sRGB storage，硬件解码与过滤；Normal、Metallic、Roughness、AO 保持 Linear。Shader 不重复 gamma 解码。
- 通道固定槽位：BaseColor=2、Normal=3、Specular=4、Reflection=5、Metallic=6、Roughness=7、CombinedMR=8、AO=9、Emissive=10、Height=11；缺图解绑并更新 sampler/hasMap。Shadow=1，IBL=12/13/14（禁用时仍初始化 sampler）。
- glTF 的 UNKNOWN[0] MR 与 DIFFUSE[1] BaseColor 别名只用于 glTF；不再因 UNKNOWN 或多张 Diffuse 推断其他格式的 PBR 工作流。旧 HEIGHT/AMBIENT 不自动解释成 Normal/Reflection；本版 Assimp 的 glTF LIGHTMAP 按其格式约定读取为 AO。
- 读取基础色、自发光、透明度和 double-sided，glTF 保留 Opaque/Mask/Blend；Auto 仅用于旧材质/人工编辑。Mask 在 Forward 和 Shadow 使用相同 alpha cutoff；Blend 关闭深度写入并使用 straight-alpha over，不生成二值阴影。
- Renderer 根据材质设置剔除和混合，并根据世界矩阵设置镜像网格的正面绕序。即使关闭剔除，OpenGL 后端也更新绕序，以便双面 Shader 正确判断正反面。法线贴图仅在 Mesh 具有 UV 与切线基时启用。
- Renderer 通过 MaterialSystem 从最终 MaterialInstance/MaterialAsset 和 Mesh 能力计算 ShaderHandle，法线变体随实例贴图增删变化；ShaderLibrary 的 get/getPass 都使用 Handle 宏，额外宏合并去重。导入阶段记录的宏不是实例渲染的唯一依据。
- 当前仅支持 UV0；非 UV0 和非恒等纹理 UV 变换会记录警告并跳过该图。多 UV、纹理 UV 变换、未压缩内嵌图片、蒙皮与标准 glTF specular-glossiness 扩展仍未实现。旧 Phong→PBR 仍是近似转换。

实现说明、兼容性变化和回归方式见 [MATERIAL_PIPELINE.md](MATERIAL_PIPELINE.md)。

### Shader Technique、Pass 与 Variant

运行时 Shader 源码已经从 `ShaderCode.cpp` 迁移到 `resources/shaders/`。`ShaderLibrary` 使用三层资源模型：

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

IBL 烘焙、灯光调试和后处理通过严格的 Pass 查询获取指定程序。材质仍可在它的 Forward Pass 不可用时回退到默认光照程序。缺失的后处理程序跳过该阶段，返回最后一个有效颜色目标。

Renderer 每 500ms 检查 Shader 文件时间戳。热重载会先编译候选 program：成功后保持 Shader 对象地址不变并替换内部 OpenGL ID；失败时保留上一版 program，日志输出源码行号和错误信息。首次失败的程序也会保留编译记录以支持重试。记录会保存尝试版本的时间戳，再次保存文件或点击 ImGui 的 `Reload Shaders` 后重试。

PBR 使用 metallic-roughness 工作流：GGX NDF、Smith/Schlick-GGX Geometry、Schlick Fresnel。直接光来自方向光和最多 4 个有限范围点光源；间接光来自 irradiance diffuse、prefiltered specular 和 BRDF LUT。glTF combined texture 按 G=roughness、B=metallic 读取；旧式 shininess 会近似转换为 roughness。

## 7. IBL 原理

Scene 保存可选 HDR 路径，Viewer 显式选择默认环境。Renderer 通过 AssetManager 解析路径，相同路径复用已有烘焙结果。只有候选的所有阶段通过 Shader、FBO 和 OpenGL 检查后才启用。空路径或失败时，渲染继续并显式清空 IBL 采样槽。缺失或无效的 HDR 等待路径变化。若烘焙程序首次加载失败，Shader 恢复后同一路径也可以重新烘焙。

`IBLSystem` 从 equirectangular HDR 生成：

1. Environment cubemap。
2. Irradiance map：环境漫反射低频卷积。
3. Prefiltered environment map：按 roughness 生成镜面反射 mip。
4. BRDF LUT：预积分视角、粗糙度与微表面 BRDF。

运行时 Shader 通过预计算纹理近似环境积分，避免逐像素执行高成本采样。

## 8. RHI 纹理与 RenderTarget

### 当前 2D 纹理契约

- `AssetManager` 解码普通图片为 RGBA8，以路径或模型内嵌图片身份和颜色空间缓存。底色等颜色贴图使用 `RGBA8_SRGB`，线性材质数据使用 `RGBA8_UNorm`。同一图片按两种格式加载会得到两个资源。
- `RenderContext::createTexture2D` 接收尺寸、格式、组合用途和采样参数。若提供初始数据，上传跨度覆盖每行像素，行距可以包含填充。调用返回前后端已接收像素，解码缓冲区随后释放。失败返回空，带资源身份的诊断保留在日志。
- RHI 返回独占资源。AssetManager 转为共享引用供材质使用，Renderer 通过 RenderTarget 持有场景与方向光阴影附件。`bindTexture2D(slot, texture)` 接收同一上下文产生的采样资源。OpenGL 将空引用绑定为 0，材质的 `has*Map` 仍逐次绘制更新。
- RenderTarget 的场景色、Bloom 和深度纹理携带附件与采样用途，目前使用 mip 0。创建和 resize 先分配整组候选附件并验证 FBO，再发布。失败时保留原目标。resize 成功会替换纹理对象，借用附件的调试 FBO 会重新绑定。场景目标 resize 失败时，Renderer 继续以之前的有效尺寸产生帧。
- `prepareFramebuffer` 验证整个附件集合，不清屏，并恢复调用方的读写绑定。已准备的 FBO 固定附件身份。`beginRendering` 返回失败时，Pass 跳过绘制。Shadow 和 Scene 的写入状态随 RenderGraph 执行更新，供后续 Pass 判断本帧资源是否可读。
- OpenGL 后端在纹理分配前单独记录上下文的遗留错误，分配后的错误用于判断本次操作结果。
- `Texture2D` 是唯一公开的 2D 纹理资源类型。`TextureDesc` 描述资源，`TextureUpload2D` 描述初始像素和行距。`RGBA8_SRGB`、`RGBA8_UNorm` 和 HDR/深度是格式值。原生纹理对象、存储和销毁位于 OpenGL 后端内部。IBL 烘焙仍保留独立的 HDR 源、Cubemap、BRDF LUT 和专用 FBO，待纹理视图支持面与 mip 后迁移。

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
- Bloom 管理 highlight、5 级 downsample、逐级 upsample 和 composite。
- Radial、Motion ping-pong、Cartoon、Ripple 统一管理。
- 删除十余个裸纹理字段和手写 delete。
- Bloom viewport 与 texel size 直接读取对应 RenderTarget 实际尺寸。
- `Renderer` 显式注入 `RenderContext&` 给子 Renderer，减少新代码对 singleton 的依赖。

## 9. C++ 知识点

### RAII 与智能指针

- RenderTarget 用 `unique_ptr` 管理 attachment 独占生命周期。
- 模型、材质、贴图缓存用 `shared_ptr` 表达跨系统共享。
- 裸指针只作为非拥有观察指针，例如 attachment 中的 texture view。

### 依赖注入

`Renderer(RenderContext&, AssetManager&)` 等构造函数使用引用表达“依赖必须存在且不由本对象拥有”，比到处访问 singleton 更易测试，也为多图形后端保留入口。

### Asset 与 Instance 分离

Asset 保存可缓存、可共享的导入数据；GameObject/Mesh/Transform 保存场景实例状态，为异步加载、序列化和多实例复用打基础。

### 模板与多态

`RenderGraph::addPass` 使用模板保存不同参数类型和 lambda，再通过 `RenderGraphPass` 基类统一执行，是异构可调用对象封装的简单实现。

## 10. 当前仍存在的问题

1. Scene/GameObject 仍大量使用裸指针，缺少 Entity Handle/Generation 校验。
2. Renderer 仍有 viewport、深度偏移、错误检查和 IBL 烘焙的直接 OpenGL 调用。现有几何提交依赖后端缓冲与 VAO 编号，Shader 参数沿用按名 uniform。
3. Technique 当前由 C++ 注册文件路径，尚缺少 JSON/YAML 资产描述、include 预处理和依赖图。
4. RenderGraph 已有资源句柄、外部资源导入、逻辑读写依赖和稳定拓扑排序；临时 RenderTarget 已可由 Pool 复用，但尚没有跨资源别名、texture/buffer 子资源生命周期和 GPU barrier。
5. 方向光阴影没有相机视锥拟合、CSM 和完善调试工具。
6. glTF alpha mode 和 double-sided 已接入；transmission、skin animation、多 UV 与纹理 UV 变换尚未实现。
7. 后处理参数多为硬编码，缺少统一设置对象与可组合效果栈。
8. 尚无 draw call、显存、GPU timestamp 等完整渲染统计。
9. CMake 仍使用全局 include 和 GLOB，已接入材质链路 CTest GPU 回归，通用 CPU 测试与 CI 仍待建立。

## 11. 后续规划与阶段状态

### 多后端路线

目前运行后端为 OpenGL。Base 的纹理和 Shader 已通过 RHI，Mesh 绘制、场景阴影和帧参数由 Renderer 消费，原全局 RenderContext 与无消费者的相机和灯光 UBO 已移除。后续按可验证的依赖推进：

1. **几何命令。** MeshResource 已持有共享 GPU 几何，Mesh 实例经渲染队列提供资源引用。接下来让索引类型和字节偏移布局进入 RHI，并由 OpenGL 后端内部持有 VAO。
2. **附件视图、绘制命令和 Shader。** 用 Default Lit 与 Shadow 验证 mip、层、深度偏移、附件保留与清除、管线状态和 Frame/Object/Material 的绑定语义。RenderTarget 已具备成组换尺寸和 OpenGL 的旧附件释放。后续加入显式后端所需的在飞资源回收。再迁移 Debug、后处理和 IBL。投影深度区间与屏幕 Y 方向要在接入第二后端前由渲染、视锥裁剪、拾取和阴影共用。
3. **Vulkan 最小路径。** 用独立后端目标和验证层跑通交换链、带贴图的索引网格、深度测试与 resize。以单图形队列、单在飞帧和最小显式资源转换验证前两阶段的契约。OpenGL 与 Vulkan 依赖由各自目标引入。
4. **RenderGraph 双后端。** Graph 声明具体用途、mip/层/深度范围并计算依赖，后端完成同步、布局转换与资源回收。先接 Shadow → Lit、Scene HDR → PostProcess → Present，再接回其余效果；用同一资产核对材质、绕序、裁剪与拾取。

### 已有能力与功能规划

- P0（已完成）：`MeshResource` 和 GPU 资源缓存，多实例共享 VAO/VBO/IBO。
- P1（已完成）：引入 Bounds，移除实例 CPU 几何副本，并构建 `RenderItem`、视锥裁剪和按 pipeline/material 排序的渲染队列。
- P2（已完成）：Shader 外置，增加 Technique/ShaderPass、宏变体与安全热重载。
- P3（进行中）：RenderGraph 已接入 RenderTargetPool；Bloom 和无历史的屏幕效果已接入临时目标。规划中包括 texture/buffer 子资源、别名与 barrier 语义。
- P4：CSM、glTF skin/alpha/transmission、SSAO、TAA、自动曝光和 GPU profiler。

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
- 不透明队列按 Shader、Material 和 MeshResource 排序；透明队列按相机距离从远到近绘制并关闭深度写入。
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

当前 Example 只负责创建窗口、初始化 Engine 和驱动主循环；ImGui 上下文、GLFW/OpenGL3 backend、文件选择器和编辑器面板由独立的 `editor_ui` target 管理。

```text
example
 ├── engine
 └── editor_ui
      ├── imgui
      ├── ImGuiFileDialog
      ├── GLFW
      └── GLAD
```

- `src/Example` 不再使用 GLOB 编译所有文件，只显式编译 `main.cpp`。
- 删除 Example 中重复的 ImGui backend 源码，统一使用 `src/3rdparty/imgui/backends` 官方实现。
- 增加 `src/Editor/EditorUI.*`，集中管理编辑器初始化、Frame 生命周期、模型/贴图选择、渲染统计、Shader 热重载和后处理控制。
- `Engine` 通过 `target_link_libraries(... PUBLIC ...)` 声明 Assimp、stb_image、GLAD 等静态库依赖，最终应用不再重复手工列出底层库。
- 为当前平铺式 GLFW 头文件增加 `<GLFW/glfw3.h>` 兼容转发头，以匹配官方 backend 的标准 include 方式。

这样调整的原因是隔离运行时引擎和开发期工具：未来可以构建不带 ImGui 的纯 Runtime，同时编辑器面板不会继续侵入 `Example/main.cpp`。

## 17. RenderGraph 2.0 阶段

RenderGraph 不再只是按提交顺序执行的 lambda 容器。每个 Pass 可以声明对逻辑资源的 `Read`、`Write` 或 `ReadWrite` 访问，Graph 在执行前根据写后读、读后写和写后写关系生成依赖边，并使用稳定拓扑排序得到执行顺序。资源可通过 `RenderGraphResourceHandle` 表达；导入目标不改变其所有权，临时目标由 `Renderer -> RenderTargetPool` 跨帧缓存、由单帧 RenderGraph 借用和归还。

```text
Pass A --write--> scene.color --read--> Pass B
Pass C --write--> shadow.depth --read--> scenePass
```

- `RenderGraphResourceAccess` 可描述兼容的资源名/身份指针，也可直接引用 `RenderGraphResourceHandle`。
- 同一外部 FBO/目标的多次导入会按 identity 去重，Scene 与 PostProcess 不会再因不同调用点生成虚假的独立依赖。
- Bloom 的高光提取、down/up mip、合成输出，以及 Radial、Cartoon、Ripple 的输出均为临时资源。当前帧保留 Graph 的借用，使调用方可以消费最终 HDR 输出。
- Motion Blur 的 A/B 目标是跨帧历史，由 PostProcessRenderer 持有。有效场景尺寸变化时释放旧目标，在启用 Motion Blur 时按需成组分配。分配失败时显示 Bloom，保持效果开启即可在至少 500 毫秒后重试。分配恢复后的首帧只使用当前颜色。场景、相机或效果切换及渲染失败同样会使历史失效。宿主可以使用 `RenderFrameOptions::resetMotionHistory` 显式标记镜头跳切。
- `RenderTargetPool` 按尺寸、颜色/深度格式和采样器匹配资源；清屏值和 debug 名称不参与分配匹配。EditorUI 显示资源数量、Pool 占用和复用次数。
- 没有资源声明的旧 `addPass` 接口仍保留，保证旧调用代码可以渐进迁移。
- `RenderGraph::Stats` 记录 Pass 数量、依赖边数量、重排数量和循环依赖数量。
- 资源依赖覆盖 Shadow、Scene、可选 Light Debug、Bloom 和后续屏幕效果。
- 检测到循环依赖时输出错误并回退到提交顺序，避免无声地跳过 Pass。
- EditorUI 的 RenderGraph 面板可查看当前帧的 Pass、依赖边、重排和循环统计。

这样做的价值是把“执行顺序”从调用者手写顺序提升为资源依赖结果，为后续 RenderTarget Pool、资源别名、Pass 合并和异步计算留出统一入口。
