# Loom AI UI

在 Loom「开始」页内提供原生 Qt 会话视图。启用 UI、Session 和 LLM 后，点击插件抽屉中间的箭头即可聊天。首次使用可通过模型按钮设置本机服务地址和模型。Enter 发送，Shift+Enter 换行。Ctrl+K 查找会话，Ctrl+N 新建会话。

本仓只处理交互与显示。模型配置、凭据、会话历史、运行和取消由后端插件管理。缺少服务时保留桌面的插件管理界面。

## 会话和报告

在侧栏设置中切换平铺、按工作区和按工作区树三种视图。手动排序支持同组内拖动、上移和下移。视图、折叠和手动顺序保留在当前页面内。Ctrl+F 打开本会话的消息目录，按呈现的内容查找提问和已完成的回答。完成的回答可预览报告，并导出 Markdown 或 PDF。

在输入框键入 `/` 查看可用操作，键入 `@` 选择资料或已完成回答中的节录。使用上下键和回车选择，Esc 收起。通过 `/attach` 可添加一个不超过 4 MiB 的本地 UTF-8 文档。

## 可选能力

- 启用压缩插件后，在已有会话输入 `/compact` 或点击「＋」中的「会话摘要」，选择截止轮次并生成预览。确认后应用。停用压缩插件仍可恢复完整上下文。
- 启用 Files 后，右上角显示工作区文件按钮。在工作区会话中打开面板并选择目录，浏览和搜索文件。选择文本文件后可点击「加入本轮资料」。
- 开启模型的图片输入后，可在「＋」中选择一张 PNG 或 JPEG。上限为 4 MiB、单边 4096 像素和总计 8 百万像素。
- 每次只附加一份资料。点击附件可移除。发送前会显示文件名、模型和接收端点供确认。取消会保留草稿，切换会话会清除待发送的资料。
- Session 确认 Agent 和 Harness 就绪后，点击「直接问答」切换为 Agent 模式。图片输入仅在直接问答可用。Agent 使用工作区文本还需要 Materials。点击「执行过程」查看公开事件。工具需要权限时会在本轮回答内显示「允许一次」和「拒绝」。
- 在 Files 工作区注册目录后，具备 Agent 检索能力时可用 `/search` 选择当前目录，或用 `@` 加 Tab 浏览子目录。发送前确认范围，检索和文件读取各自审批。结果窗口可跳转到原工作区文件及匹配行。
- 「＋」中的「Agent 预设」列出本机服务提供的文本能力。使用 `/plan` 制定计划并勾选步骤，使用 `/ask` 开启用户询问。按提示选择选项、填写自定义答复或跳过本题，Ctrl+Enter 提交。切换为直接问答可退出预设。

## 独立构建

使用与 Workbench 契约 7 一致的 MSVC x64 工具链。设置 `PLUGIN_RUNTIME_WORKBENCH_SDK`、`PLUGIN_RUNTIME_QT5152_ROOT`、`LOOM_AI_CONTRACTS` 指向已安装的 SDK 0.4.0、Qt 5.15.2 和 LoomAiContracts 2。只需本仓源代码。

```powershell
cmake --preset msvc-release
cmake --build --preset msvc-release
ctest --preset msvc-release
```

生成 `build/msvc-release/loom_ai_ui.pluginpkg` 及 `plugin-release.json`。详见[开始页设计](docs/start-page.md)。
