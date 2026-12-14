# Loom AI UI

在 Loom「开始」页内提供原生 Qt 会话视图。启用 UI、Session 和 LLM 后，点击插件抽屉中间的箭头即可聊天。首次使用可通过模型按钮设置本机服务地址和模型。Enter 发送，Shift+Enter 换行。Ctrl+K 查找会话，Ctrl+N 新建会话。

本仓只处理交互与显示。模型配置、凭据、会话历史、运行和取消由后端插件管理。缺少服务时保留桌面的插件管理界面。

## 独立构建

使用与 Workbench 契约 7 一致的 MSVC x64 工具链。设置 `PLUGIN_RUNTIME_WORKBENCH_SDK`、`PLUGIN_RUNTIME_QT5152_ROOT`、`LOOM_AI_CONTRACTS` 指向已安装的 SDK 0.4.0、Qt 5.15.2 和 LoomAiContracts 2。只需本仓源代码。

```powershell
cmake --preset msvc-release
cmake --build --preset msvc-release
ctest --preset msvc-release
```

生成 `build/msvc-release/loom_ai_ui.pluginpkg` 及 `plugin-release.json`。预览版覆盖基础问答。详见[开始页设计](docs/start-page.md)。
