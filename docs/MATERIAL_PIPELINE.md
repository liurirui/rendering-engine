# 模型材质链路修复与验收

## 问题与责任层

| 责任层 | 根因 | 当前修复 |
| --- | --- | --- |
| Texture/Asset | 解码失败仍产生黑图对象，非空指针使通道开启 | 失败对象 id=0；缓存拒绝无效资源；hasMap 检查有效性，失败项允许重试 |
| Asset | embedded 键只有目录和 `*0`；图片颜色与数据用途未区分 | 完整模型身份+图片引用；外部和内嵌缓存均区分 sRGB/Linear |
| Import | HEIGHT 当 Normal、AMBIENT 当 Reflection、UNKNOWN 推断 PBR | 移除通用语义猜测，glTF 别名限定格式；不支持的用途明确记录 |
| Import | 节点重复提取同一源 Mesh | 按 Assimp mesh 索引提取一次，节点保存共享索引 |
| Material | 自发光、纯色、Alpha 与双面数据不完整 | 补齐因子与显式 AlphaMode，兼容本版 Assimp glTF LIGHTMAP→AO；实例编辑继续复制共享资产 |
| MaterialSystem | 动态槽难以检查，缺图残留 sampler/binding | 固定语义槽，每次完整更新与解绑；hasMap=false 时不参与采样 |
| MaterialSystem/ShaderLibrary | 实例增删法线图后仍使用资产导入时的宏；getPass 忽略 Handle 宏 | Renderer 通过 MaterialSystem 按最终材质与 Mesh 切线能力选择变体；get/getPass 合并并去重 Handle 和调用方宏 |
| Texture | resize 丢失 sRGB storage，失败纹理仍可进入 resize | 重分配保持颜色空间，拒绝 resize 无效纹理 |
| RHI | 剔除和混合会继承旧状态，关闭剔除后正面绕序也会残留 | 更新剔除开关与正面绕序，按附件设置混合。索引上传使用 COPY_WRITE，避免 VAO 0 的 element 状态问题 |
| Shader | GGX 分母下限 0.001 压坏低粗糙度峰值 | 稳定分母表达、匹配最小 roughness 的数值下限；处理 V+L 退化 |
| Shader | tangent 使用逆转置矩阵；颜色重复/近似解码 | tangent 使用模型线性变换，片元正交化；颜色由硬件 sRGB 解码 |
| Forward/Shadow | straight RGB 配 premultiplied blend，Mask 没有裁剪阴影 | straight-alpha blend；共享 cutoff 与纹理 alpha；透明对象不画二值阴影 |

缺失图原来可能“开启通道”，不代表一定采到上一材质。旧代码每次更新 hasMap，但加载失败图和错误语义映射会令 hasMap 合法地变成 true。新绑定仍保留显式分支；清空槽位是确定绑定状态的一部分，导入和加载修复才处理数据根因。

## 使用与兼容性

- Inspector 增加 Alpha Mode（Auto/Opaque/Mask/Blend）、Alpha Cutoff 和 Double Sided。glTF Opaque 不因 opacity<1 自动转成透明；手工希望透明时选择 Blend。
- Opaque 输出 alpha=1；Mask 使用 opacity×baseColor alpha 与 cutoff 比较；Blend 保留该 alpha。透明按物体中心排序，交叠透明面的排序限制仍存在，不支持折射透射或彩色透明阴影。
- 旧示例 `map_Bump` 中伪装成高度图的 normal、`map_Ka` 中的反射图不再自动启用。应在资产中声明正确语义；真实高度图没有被当成法线读取。旧 Phong specular/shininess 到 PBR 的转换仍是近似，不保证与 DCC 的旧光照模型一致。
- BaseColor/Emissive/Specular 以 sRGB 方式加载。手动给 Material 赋图时，应使用 `AssetManager::loadTexture2D(path, true)`；数据图使用默认 false。
- MaterialInstance 增删法线贴图后，Renderer 自动重新选择正常/法线贴图变体；没有 UV/切线基的 Mesh 不选择法线贴图变体。ShaderHandle 内的其他宏保留，`getPass` 的额外宏与 Handle 宏合并去重。
- 支持逐图选择 UV0 或 UV1，保留 glTF 过滤与 U/V 寻址。超出范围的索引和 Assimp 返回的非恒等 UV 变换会警告并跳过对应贴图。glTF 2.0 基础色、金属粗糙度、法线、遮蔽和自发光从源 JSON 补读 KHR_texture_transform。扩展的 texCoord 优先，扩展指定 UV0、UV1 之外的坐标集或变换值非法时拒绝本次导入。关闭导入翻转时用 V 翻转对变换做坐标系转换。未压缩 embedded、蒙皮、transmission 与部分 glTF 扩展仍属规划。异步请求在后台导入、解码，在设备线程上传并发布。
- 运行时读取 `resources/shaders`，主仓库通过子模块指针固定配套的 Shader 版本。

## 可重复验收

```powershell
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

测试使用隐藏 OpenGL 4.2 Core 窗口，需要支持相应版本的 GPU/驱动；创建 Context 失败会报失败，不伪装为通过。测试资产为仓库自带的最小合成 glTF/OBJ，无新增第三方依赖。

覆盖同目录不同 embedded 图片及像素身份、共享源 Mesh、缺失/损坏图片、颜色空间缓存隔离、等价路径、旧材质语义与因子、全图→空图→单图连续绑定、禁用 IBL sampler 校验、实际生产 Shader 的 GGX 峰值、packed MR 的 G/B 及 AO 的 R/strength、无图颜色/Opaque/Mask/Blend 输出。集成场景包含 Mask 与 Blend 对象，运行 Origin/Bloom/Radial/Afterimage/Cartoon/Ripple 及 resize。

补充回归覆盖实例添加/移除法线图、不支持切线基时禁用变体、共享资产不变、getPass 的 Handle 宏与重复宏、sRGB resize 和失败纹理 resize。新增测试在补修前复现 `getPass ignored ShaderHandle defines`，补修后通过；OpenGL debug error 会直接使测试失败。

绘制状态回归先绑定顺时针且开启剔除的管线，再切换到逆时针双面管线。它检查 OpenGL 的实际剔除状态和正面绕序，覆盖双面 Shader 依赖的正反面判定。

实际结果：Release 构建通过，CTest 1/1 通过；roughness=0.1、N·H=1 的 GPU GGX 值约 3183，修复前约 0.1。检查 `logs/material-regression/engine.log`：无 Shader 编译/链接、FBO 或 OpenGL debug error；缺失图片和损坏图片错误为测试有意构造，另有旧 HEIGHT/AMBIENT 跳过警告。测试检查 glGetError，未降低日志级别。

人工操作验收：加载模型，选择 Mesh，在 Material 中切换 Opaque/Mask/Blend，调整 opacity/cutoff 并切换 Double Sided。预期 Opaque 保持不透明、Mask 与阴影同步裁剪、Blend 连续透明且不画二值阴影，Reset Material to Asset 恢复导入值。本轮编译并自动验证底层行为，未执行鼠标面板操作或多厂商 GPU 比对。
