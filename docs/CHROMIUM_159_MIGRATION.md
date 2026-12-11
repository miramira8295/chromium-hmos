# Chromium 159 首包与待决定事项

目标为 Chromium 159.0.8154.102，提交 ae6123d9913418135bb46a44cb8ceaea1f626601。M158 对照构建为 build-9208686f。

| 待决定事项 | 首包处理 | 验证与后续决定 |
| --- | --- | --- |
| 单进程回退需兼容已安装 MV3 扩展（需求已确认，真机验收待完成） | 首包保留 M159 的来源访问、扩展身份和提交检查。 | 见「单进程与 MV3 扩展身份」的真机验收和回退条件。 |
| 私有 Variations 试验种子的旧平台编号 | Android Desktop 使用上游编号 10，OHOS 使用 11。只指定旧值 10 的试验将不再匹配 M159 OHOS。 | 若曾分发这类种子，需决定重发编号 11 的时间，以及仍在 M158 的设备如何过渡。 |
| 旧版 GLES 驱动的支持范围 | 首包采用 M159 的流缓冲上传和 ETC1 能力判断，移除五条已无对应上游开关的 OHOS 驱动规则。 | 确认支持机型是否包含下述 GPU。若包含，按对应渲染场景验收后，决定是否维护机型专用兼容处理。 |

## 旧版 GPU 驱动

规则编号来自 OHOS 的 `gpu_driver_bug_list.json`。首包移除 900、901、904、910、914 后，该表仍有 74 条 OHOS 规则。改动见适配提交 `1df202d8`。

- **900、901、904、914，流缓冲上传。** M158 为 GLES 低于 3.0 的 Imagination 和 ARM 驱动启用客户端数组。在这条路径中，Mali-4xx 和 PowerVR SGX 540 使用 1 字节占位缓冲。M159 已移除该路径，改用实际请求大小上传，原占位分配随之消失。若仍支持这些驱动，需在持续更新顶点缓冲的正常绘制场景比较流畅度和画面。 [M158 缓冲处理](https://chromium.googlesource.com/chromium/src/+/03768130ff041b65ae5b9ec12e4f1902756ffb44/gpu/command_buffer/service/buffer_manager.cc#456) · [M159 缓冲处理](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/gpu/command_buffer/service/buffer_manager.cc#426)
- **910，PowerVR SGX 5 系列的 ETC1 压缩纹理。** M158 对这类驱动关闭非 2 的幂尺寸的 ETC1 纹理能力。M159 按驱动暴露的 ETC1 扩展报告该能力，原有机型例外已取消。若支持名单包含 SGX 5，需在该 GPU 上确认实际后端、纹理显示和稳定性。 [M158 能力判断](https://chromium.googlesource.com/chromium/src/+/03768130ff041b65ae5b9ec12e4f1902756ffb44/gpu/command_buffer/service/gles2_cmd_decoder_passthrough.cc#1558) · [M159 能力判断](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/gpu/command_buffer/service/gles2_cmd_decoder_passthrough.cc#1656)

## 单进程与 MV3 扩展身份

M159 的 `SiteInstanceGotProcessAndSite` 根据浏览器持有的 SiteInstance 安全主体和对应 profile 的已启用扩展登记进程，并检查 guest 和沙箱状态。`ProcessMap` 每个渲染进程 ID 只关联一个扩展 ID。禁用或卸载时，Registrar 从启用集合移除扩展并停用其 worker 队列，进程终止时 ExtensionService 清理进程映射。[登记逻辑](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/chrome/browser/extensions/chrome_content_browser_client_extensions_part.cc#769) · [进程映射](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/extensions/browser/process_map.cc#66)

单进程模式下，普通页和扩展共享一个渲染进程 ID。该 ID 单独不足以证明具体文档或 worker 的身份。首包沿用用户显式选择的单进程和安全启动模式。若实测无法满足扩展身份要求，待用户决定是否在界面提示，通过显式选择原生子进程或手机 fork 并冷启动来运行扩展。[上游进程选择](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/content/browser/renderer_host/render_process_host_impl.cc#5016)

真机验收仍待执行。在单进程与多进程下分别启用两个可区分的 MV3 测试扩展，打开各自的扩展页面并唤醒 worker，确认每个扩展能写入和读回自己的测试标记。冷启动后复核，再依次禁用、重新启用和卸载，确认停用项停止响应、另一扩展持续工作，普通网页保持普通网页上下文。每次仅记录构建号、设备、实际进程模式、测试步骤和通过或失败结果。
