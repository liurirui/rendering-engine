# 显式 Bloom Mask

## 目的

默认 Emissive mask 模式让材质声明泛光来源。因此即使感知亮度较低，蓝色自发光也能形成光晕。Scene highlights 模式可供需要镜头辉光的应用选择。

## 渲染流程

场景 RenderTarget 现在包含两个颜色附件：

| 附件 | 内容 |
| --- | --- |
| `colorAttachments[0]` | HDR 场景颜色，供 Tone Mapping 和最终合成使用 |
| `colorAttachments[1]` | HDR Bloom Mask，只包含明确声明的泛光来源 |

PBR 材质 Shader 通过 MRT 同时写入两个附件。场景颜色包含直接光、IBL 和自发光，Bloom Mask 接收材质的自发光颜色。Editor 的 Light Markers 开关只叠加调试颜色。调试 Pass 共享场景深度做遮挡测试，FBO 只挂载场景颜色和深度。写入场景深度的不透明和 Mask 材质可以遮挡标记，Blend 材质保留透视调试标记的叠加行为。

Emissive mask 的半尺寸第一层直接读取遮罩 RGB。Scene highlights 的第一层读取色调映射前的场景 HDR，因此足够亮的照明、镜面反射及已画入场景颜色的调试标记也会参与。两个模式都读取单采样附件，后续共用降采样、重建和按强度加回 HDR 的合成步骤。

Scene highlights 在半尺寸目标每个像素周围，按源纹素宽高的一半向四个对角方向采样。每个样本取非负 RGB 的线性 Rec.709 亮度 L。硬阈值 T 提取 max(L−T,0)，软膝半宽 K 在 T−K 到 T+K 间作二次过渡，在 T 处贡献 K/4。按提取量与 L 的比例缩放 RGB 以保留色相，黑色贡献零。四个样本提取后等权平均。T 和 K 都以曝光前场景亮度表示，T 至少为零，K 限制在 [0,T]。默认 T=1、K=0.5。

## 扩展方式

后续可以在材质数据中增加 `emissiveBloomIntensity`，或为粒子、特效添加独立的 Bloom 写入策略。需要保持 Scene Color 与 Bloom Mask 的职责分离，不能通过提高 PointLight 的真实强度来模拟泛光。
