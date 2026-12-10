# Chromium 159 首包与待决定事项

目标为 Chromium 159.0.8154.102，提交 ae6123d9913418135bb46a44cb8ceaea1f626601。M158 对照构建为 build-9208686f。

| 待决定事项 | 首包处理 | 验证与后续决定 |
| --- | --- | --- |
| 单进程回退需兼容已安装 MV3 扩展（需求已确认，真机验收待完成） | 首包保留 M159 的来源访问、扩展身份和提交检查。 | 真机验收项目和待决定的回退行为见下节。 |
| 私有 Variations 试验种子的旧平台编号 | M159 上游将编号 10 分配给 Android Desktop，首包将 OHOS 的 Study 平台编号调整为 11。 | 确认是否曾自行分发过指定旧编号 10 的 OHOS 种子。若有，确认来源、重发策略和已安装设备的过渡方式。 |

## 单进程与 MV3 扩展身份

M159 的 `SiteInstanceGotProcessAndSite` 根据浏览器持有的 SiteInstance 安全主体和对应 profile 的已启用扩展登记进程，并检查 guest 和沙箱状态。`ProcessMap` 每个渲染进程 ID 只关联一个扩展 ID。禁用或卸载时，Registrar 从启用集合移除扩展并停用其 worker 队列，进程终止时 ExtensionService 清理进程映射。[登记逻辑](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/chrome/browser/extensions/chrome_content_browser_client_extensions_part.cc#769) · [进程映射](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/extensions/browser/process_map.cc#66)

单进程模式下，普通页和扩展共享一个渲染进程 ID。该 ID 单独不足以证明具体文档或 worker 的身份。首包沿用用户显式选择的单进程和安全启动模式。若实测无法满足扩展身份要求，待用户决定是否在界面提示，通过显式选择原生子进程或手机 fork 并冷启动来运行扩展。[上游进程选择](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/content/browser/renderer_host/render_process_host_impl.cc#5016)

真机验收仍待执行。在单进程与多进程下分别启用两个可区分的 MV3 测试扩展，打开各自的扩展页面并唤醒 worker，确认每个扩展能写入和读回自己的测试标记。冷启动后复核，再依次禁用、重新启用和卸载，确认停用项停止响应、另一扩展持续工作，普通网页保持普通网页上下文。每次仅记录构建号、设备、实际进程模式、测试步骤和通过或失败结果。
