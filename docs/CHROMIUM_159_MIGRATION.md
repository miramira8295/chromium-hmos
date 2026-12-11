# Chromium 159 首包决策与验收

目标为 Chromium 159.0.8154.102，提交 ae6123d9913418135bb46a44cb8ceaea1f626601。M158 对照构建为 build-9208686f。

适配提交 `f9d32892`（CI 构建 `build-f9d32892`，ELF Build ID `fa5e2f2f2a98a8991067c40dff631cd2f74252f5`，合入 `patches/ohos-device-trust-159.patch`）已在 Mate 70 Pro+ 完成全量真机验收；后续提交 `89767954`（CI 构建 `build-89767954`，ELF Build ID `5665c3e519efaaf1548fe9908cf4c332e7a863e2`）补充将 `setAccessibilityEnabled` 与 `updatePreferredLanguages` 纳入 `kSupportedCommands[]`。Lumie 壳仓库 `main` 分支（`fedbbe5` 合并后更新为 `7d7acb1`）已切换为默认 Chromium 159（`hmos-159-adapter`），并完成手机与宽屏 `1.1.0 (1001000)` Debug 签名 HAP 打包与校验。

| 事项 | 首包决策 |
| --- | --- |
| 用户安装的扩展 | 采用方案 B，仅在多进程模式运行。手动单进程和安全启动暂缓加载，保留安装状态和数据。 |
| 扩展请求的 Origin | 采用 M159 的请求来源处理。提交 `204345b2` 有意移除了全局删除扩展 Origin 的补丁。 |
| 私有 Variations 平台编号 | OHOS 采用 11。项目确认未向 M158 下发限定旧编号 10 的私有种子，无需迁移。 |
| 旧版 GLES 驱动 | 保留提交 `1df202d8` 对五条旧规则的删除。Mali-4xx 和 PowerVR SGX 5 均在 Lumie 的目标设备范围之外。 |

## 旧版 GPU 驱动

规则编号来自 OHOS 的 `gpu_driver_bug_list.json`。首包移除 900、901、904、910、914 后，该表仍有 74 条 OHOS 规则。改动见适配提交 `1df202d8`。

- **900、901、904、914，流缓冲上传。** M158 为 GLES 低于 3.0 的 Imagination 和 ARM 驱动启用客户端数组。在这条路径中，Mali-4xx 和 PowerVR SGX 540 使用 1 字节占位缓冲。M159 已移除该路径，改用实际请求大小上传，原占位分配随之消失。[M158 缓冲处理](https://chromium.googlesource.com/chromium/src/+/03768130ff041b65ae5b9ec12e4f1902756ffb44/gpu/command_buffer/service/buffer_manager.cc#456) · [M159 缓冲处理](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/gpu/command_buffer/service/buffer_manager.cc#426)
- **910，PowerVR SGX 5 系列的 ETC1 压缩纹理。** M158 对这类驱动关闭非 2 的幂尺寸的 ETC1 纹理能力。M159 按驱动暴露的 ETC1 扩展报告该能力，原有机型例外已取消。[M158 能力判断](https://chromium.googlesource.com/chromium/src/+/03768130ff041b65ae5b9ec12e4f1902756ffb44/gpu/command_buffer/service/gles2_cmd_decoder_passthrough.cc#1558) · [M159 能力判断](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/gpu/command_buffer/service/gles2_cmd_decoder_passthrough.cc#1656)

## 单进程与 MV3 扩展身份

M159 的 `SiteInstanceGotProcessAndSite` 根据浏览器持有的 SiteInstance 安全主体和对应 profile 的已启用扩展登记进程，并检查 guest 和沙箱状态。`ProcessMap` 每个渲染进程 ID 只关联一个扩展 ID。禁用或卸载时，Registrar 从启用集合移除扩展并停用其 worker 队列，进程终止时 ExtensionService 清理进程映射。[登记逻辑](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/chrome/browser/extensions/chrome_content_browser_client_extensions_part.cc#769) · [进程映射](https://chromium.googlesource.com/chromium/src/+/ae6123d9913418135bb46a44cb8ceaea1f626601/extensions/browser/process_map.cc#66)

单进程模式下，普通页和扩展共享一个渲染进程 ID。首包保留 M159 的来源校验、扩展身份校验和 bad-message 处理。以本次启动的实际进程模式为准，在加载用户扩展、恢复扩展页、唤醒 worker 或注入内容脚本之前执行模式判断。扩展入口提示“扩展需要多进程模式，切换并重启后可使用”。由用户选择是否切换。

Mate 70 Pro+ 的扩展验收覆盖以下场景。

- 多进程下安装两个可区分的 MV3 扩展，分别验证页面、worker 消息、存储隔离和冷启动持久化，再核对禁用、重新启用与卸载。
- 保存一个打开的扩展页后，分别用手动单进程和安全启动恢复会话，确认浏览器可用、扩展暂停、用户能看到原因。切回多进程并冷启动后，核对原启用状态和数据。
- 普通网页的 OAuth 弹窗回传单独验收。覆盖允许保留 opener 的登录流程，以及站点通过 COOP 要求隔离的流程。若前者出错，单独定位浏览实例切换原因，保留后者的隔离行为。

## 真机验收记录（Mate 70 Pro+）

- **全量功能与架构验收（`build-f9d32892`，ELF Build ID `fa5e2f2f2a98a8991067c40dff631cd2f74252f5`）**：
  - 冷启动（9 进程、Mode 1 `fork=true skiaVulkan=true`、JIT 启用）及 `device-check` 通过，`faultloggerCount: 0`、`crashLines: []`。
  - 8 块 OHOS 能力回归通过：Mode 1（ANGLE/Skia DMSAA+HDR/Media `suite1`–`suite3` 与 `webcodecs_probe` 96 hw/288 total/显示合成/运行时核心 Chrome 159 + JIT/Wasm/Worker/设备与硬件能力/交互与系统集成）、Mode 4（GaneshVulkan + WebGPU）、Mode 5（GraphiteDawn + WebGPU + `dawn_probe_extra` + `suite4` 90 visible frames）。
  - MV3 方案 B 双扩展（`MV3 验收 A` 与 `MV3 验收 B`）通过：多进程安装、popup->SW->隔离 `chrome.storage.local`、停用与卸载、手动单进程（`phoneFork=false`）及安全启动（`RecoveryAbility` / `safe=true`）暂停（“扩展程序已暂停”）与恢复后状态及 UUID 持久化。
  - 跨源 OAuth 弹窗（`hasOpener: true`、`received: true`、`popupClosed: true`）与 COOP `same-origin` 隔离（`openerIsNull: true`、`COOP_ISOLATED`、`messageReceived: false`）均通过。
- **壳命令白名单补丁包（`build-89767954`，ELF Build ID `5665c3e519efaaf1548fe9908cf4c332e7a863e2`）**：已完成 `engine.har` 集成、手机/宽屏 Debug HAP 构建校验及 Mate 70 Pro+（`3EV0224B16014691`，`com.miramira8295.lumiebrowser`）真机安装与冷启动冒烟：`fork=true skiaVulkan=true` 9 进程稳定运行，`first shared NativeBuffer frame presented`，`faultlogger` 新增 `0`，`hilog` 中 `rejected browser command` 计数为 `0`。
