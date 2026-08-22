# 编辑器对象选择

当前编辑器已经支持基于屏幕射线的对象和网格选择。

## 流程

```text
鼠标点击视口
    -> 屏幕坐标转换为世界空间射线
    -> 射线与 Mesh 世界 AABB 相交
    -> 选择距离最近的 GameObject/Mesh
    -> Scene Hierarchy 和选中信息面板同步显示
```

## 当前实现

- `Scene::pickObject` 负责生成射线并执行 AABB 拾取。
- `EditorUI` 保存当前选中的 `GameObject` 和 `Mesh`。
- Scene Hierarchy 递归显示导入模型的真实节点树，可以直接选择节点或节点下的特定网格。
- 选中后会显示对象名称、网格名称和材质名称。

节点选择与网格选择具有不同语义：节点将作为后续 Transform 操作的目标；选择 Mesh 才会指定后续 Material Inspector 的编辑目标。第一版使用 CPU Bounds 拾取，不依赖额外的 GPU ID Render Pass。后续实现材质 Inspector 时，应以当前选中的 Mesh 为编辑目标，并通过 MaterialInstance 保存对象级覆盖参数。
