# OHOS 8-Block On-Device Regression Suite

可复用的鸿蒙浏览器 8 大模块真机回归测试套件（用于 Chromium 158 基线留存与 Chromium 159 升级后全量对比回归）。

## 目录结构

- `index.html`：8 大模块统一测试入口与实时报告状态看板。
- `run.py`：统一 CLI 入口（合成音视频测试素材、`Range` HTTP 测试服务、自动管理 `hdc rport` / 退出清理 `fport rm`、采集设备侧遥测、运行宿主机单测）。
- `test_regression_suite.py`：本套件自检单测（页面链接完整性、媒体引用一致性、`Range` / `/report` 闭环验证）。
- `native/ohos_gfx_probe.c`：底层 `OH_NativeBuffer` / Vulkan / EGL 硬件互操作 C 探针源码（真机端按需使用 NDK `clang` 编译验证）。
- `media/`（`.gitignore` 忽略，不入库）：由 `run.py generate-media` 本地生成的 13 个音视频素材与下载示例文件 `lumie-audit-sample.txt`。
- `reports/`（`.gitignore` 忽略，不入库）：真机运行各页面后自动 `POST /report?suite=...` 回传的 JSON 结果及 `device-check` 输出。

## 快速开始（158 / 159 同流程对照）

```bash
# 1. 运行宿主机单测与回归套件自检（可加 --lumie /path/to/Lumie 顺带跑 Lumie 全部 68 个测试）
python3 docs/test-pages/ohos-regression/run.py host-tests

# 2. 本地生成媒体测试素材（首次或加 --force 强制重生成，要求本机已安装 ffmpeg）
python3 docs/test-pages/ohos-regression/run.py generate-media

# 3. 启动本地测试服务并自动配置手机端口转发（Ctrl-C 退出时自动 fport rm 清理隧道）
python3 docs/test-pages/ohos-regression/run.py serve --port 18790
# 手机浏览器打开: http://localhost:18790/

# 4. 在测试窗口运行完毕后，一键采集进程树 / JIT / GPU / 无障碍 / TTS / faultlogger 状态
python3 docs/test-pages/ohos-regression/run.py device-check
```

## GPU / 运行时 5 模式回归检查矩阵（`lumie://flags`）

| 模式 | `phoneFork` | `skiaVulkan` | `skiaGraphite` | `webGpu` | `angleVulkan` | 重点覆盖探针 |
|---|---|---|---|---|---|---|
| Mode 1（默认态） | `true` | `true` | `false` | `false` | `false` | ANGLE 零拷贝、Skia DMSAA/HDR、Media 1–4、Display、Runtime Core、Hardware、Interaction |
| Mode 2（GLES 基线） | `true` | `false` | `false` | `false` | `false` | ANGLE GLES Regression、WebGL Aquarium、Audio/Video |
| Mode 3（单进程 + ANGLE Vulkan） | `false` | `false` | `false` | `false` | `true` | `angle_webgl_regression.html`（MSRTT 4x / OcclusionQuery） |
| Mode 4（GaneshVulkan + WebGPU） | `true` | `true` | `false` | `true` | `false` | `dawn_probe.html`、`dawn_probe_extra.html`、`angle_webgl_regression.html` |
| Mode 5（GraphiteDawn + WebGPU） | `true` | `true` | `true` | `true` | `false` | `dawn_probe.html`、`dawn_probe_extra.html`、`media_suite4_graphite_video.html` |

验证完成后记得在 `lumie://flags` 恢复默认态（`phoneFork=true, skiaVulkan=true, skiaGraphite=false, webGpu=false, angleVulkan=false`）。
