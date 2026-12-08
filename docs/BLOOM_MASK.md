# 显式 Bloom Mask

## 目的

Bloom 不再从最终场景颜色使用 Rec.709 亮度阈值推断。红、绿、蓝三种颜色的感知亮度不同，单一阈值会让红光和蓝光被错误过滤；同时普通材质被强光照亮也可能误进入 Bloom。

## 渲染流程

场景 RenderTarget 现在包含两个颜色附件：

| 附件 | 内容 |
| --- | --- |
| `colorAttachments[0]` | HDR 场景颜色，供 Tone Mapping 和最终合成使用 |
| `colorAttachments[1]` | HDR Bloom Mask，只包含明确声明的泛光来源 |

PBR 材质 Shader 通过 MRT 同时写入两个附件。场景颜色包含直接光、IBL 和自发光，Bloom Mask 接收材质的自发光颜色。Editor 的 Light Markers 开关只叠加调试颜色。调试 Pass 共享场景深度做遮挡测试，FBO 只挂载场景颜色和深度。写入场景深度的不透明和 Mask 材质可以遮挡标记，Blend 材质保留透视调试标记的叠加行为。

后处理高亮提取 Pass 只采样场景的 Bloom Mask 附件，之后继续执行 downsample、upsample 和 Bloom 合成。普通光照、镜面高光和环境光不会因为 RGB 亮度阈值自动产生泛光。

## 扩展方式

后续可以在材质数据中增加 `emissiveBloomIntensity`，或为粒子、特效添加独立的 Bloom 写入策略。需要保持 Scene Color 与 Bloom Mask 的职责分离，不能通过提高 PointLight 的真实强度来模拟泛光。
