# ZanPS 任务台账

> 台账只记录未修缺陷与未开工/在建的结构性任务；结单即移出，过程细节入 git commit。

## 结构性里程碑

- [ ] **M1-2（进行中）**：瓦片画布引擎已验证核心（`PsTileDocument` 128×128 COW / 混合 / 选区 / Undo/Redo）；待接入 `PsCanvasControl` + 选区蚂蚁线 + `ImageCodec` PNG/JPG/BMP 导入导出
- [ ] **M2-1**：接入 `Zan.Ai` `ToolAgent` + `ToolRegistry`，实现自然语言多步修图（全步进 HistoryStack）
- [ ] **M2-2**：双模式 AI 账号与模型配置弹窗（支持官方账户登录态 + 用户自定义 OpenAI 兼容 Endpoint/Key）
- [ ] **M3-1**：选区上下文悬浮条（Generative Fill / AI 消除 / 智能抠图），基于 `Zan.Net` 对接图像生成与局部重绘 API
