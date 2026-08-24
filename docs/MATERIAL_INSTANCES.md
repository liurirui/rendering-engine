# 材质资产与实例覆盖

`MaterialAsset` 是模型导入阶段创建的共享基础材质，包含 ShaderHandle、PBR 参数和贴图引用。它属于 `ModelAsset`，不得由编辑器直接修改。

每个场景 `Mesh` 可选地持有一个 `MaterialInstance`：首次在 Inspector 编辑 base color、emissive、metallic、roughness 或 opacity 时，实例从基础材质复制当前数据。未编辑的 Mesh 不创建实例，仍直接共享基础材质。

```text
MaterialAsset（共享导入资产）
    └─ Mesh.materialAsset
          └─ 首次编辑
              └─ Mesh.materialInstance（该 Mesh 独有的复制数据）
                    └─ MaterialSystem 绑定实例数据
```

因此，修改一个模型实例的材质参数不会影响其他实例或同一资产中使用相同材质的其他 Mesh。Inspector 的 `Reset Material to Asset` 会删除当前 Mesh 的实例覆盖并恢复基础材质。

当前版本只支持参数覆盖，不支持替换基础 Shader 或贴图。贴图覆盖和场景序列化将作为后续阶段实现；实际 Shader 与 OpenGL 绑定仍只能由 `MaterialSystem` 执行。
