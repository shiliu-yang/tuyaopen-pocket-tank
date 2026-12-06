# Pocket Tank — Tuya Ray MiniApp Panel

[中文](#中文) | [English](#english)

---

## 中文

本目录是 **口袋鱼缸（Waveshare T5AI）** 的涂鸦控制面板小程序，基于 **Ray.js + `@ray-js/panel-sdk` + `@ray-js/smart-ui`** 开发。

### 功能概览

- **水族状态主卡片**：展示设备在线/离线/预览状态、当前鱼数量（`fish_count`）、电池电量（`battery_pct`），以及「远程投喂」主按钮（`feed`）。
- **屏幕亮度控制**：`5–100%` 滑块调节 + 柔和（25%）/ 标准（60%）/ 高亮（100%）快捷档位（`brightness`）。
- **声音与音量控制**：`0–100%` 滑块调节 + 静音 / 轻柔 / 标准 / 最大快捷档位，点击喇叭图标可一键静音或恢复上次音量（`volume`）。
- **息屏休眠**：一键切换设备息屏休眠与唤醒（`sleep_mode`）。
- **双语 & 深浅双主题**：内置中英文自动切换（`src/i18n/`），并在 `src/app.less` 中通过 `:root` / `:root[theme='dark']` 完整适配浅色与深色模式。

### DP 映射表

与微雪 T5AI 固件（`source/embedded/include/pocket_tank_cloud.h`）保持一致：

| DP ID | Code | 类型 | 模式 | 范围 / 说明 |
|---|---|---|---|---|
| `101` | `feed` | `bool` | `rw` | 远程投喂鱼食 |
| `102` | `brightness` | `value` | `rw` | `5–100`，步进 `5`，单位 `%` |
| `103` | `sleep_mode` | `bool` | `rw` | 息屏休眠开关 |
| `104` | `battery_pct` | `value` | `ro` | `0–100`，单位 `%` |
| `106` | `volume` | `value` | `rw` | `0–100`，步进 `5`，单位 `%`（`0` 为静音） |
| `107` | `fish_count` | `value` | `ro` | `0–20`（避开标准功能 DP `105 basic_private`） |

### 目录结构

```text
source/miniapp/
├── project.tuya.json          # 涂鸦小程序配置（appid、projectId、Kit 版本）
├── package.json               # 依赖与构建脚本（含 --no-sourcemap）
├── ray.config.ts              # Ray 构建与别名配置
├── typings/                   # 涂鸦 Kit 类型定义
└── src/
    ├── app.tsx                # SdmProvider 与本地离线预览桥接
    ├── app.config.ts          # 窗口配置与页面注册
    ├── app.less               # 浅色 / 深色主题变量（--app-*）
    ├── config/dpCodes.ts      # 6 个自定义 DP code 常量
    ├── devices/
    │   ├── schema.ts          # DP Schema 定义（对应云端 101–104、106–107）
    │   └── index.ts           # SmartDeviceModel + dpKit + 离线预览回环
    ├── i18n/                  # 中英文国际化（zh.ts / en.ts / index.ts）
    └── pages/home/
        ├── index.tsx          # 主控制面板页面
        ├── index.config.ts    # 页面配置
        └── index.module.less  # 模块化样式（全部引用 --app-* 变量）
```

### 本地开发与构建

```bash
cd source/miniapp

# 安装依赖（国内网络可加 --registry=https://registry.npmmirror.com）
npm install

# 本地 Web 预览
npm start

# 构建涂鸦小程序生产包（输出至 dist/tuya，已关闭 sourcemap，约 0.88 MB）
npm run build
```

若工作区包含 TuyaOpen IDE 校验脚本，可在仓库根目录执行静态检查（包体、主题 token、Schema 等）：

```bash
node .agents/skills/miniapp-development-workflow/scripts/validate.mjs source/miniapp
```

---

## English

This directory contains the Tuya control panel MiniApp for **Pocket Tank (Waveshare T5AI)**, built with **Ray.js**, `@ray-js/panel-sdk`, and `@ray-js/smart-ui`.

### Features

- **Aquarium Hero Card**: Online/offline/preview status, live fish count (`fish_count`), battery percentage (`battery_pct`), and one-tap **Feed Fish** action (`feed`).
- **Screen Brightness**: `5–100%` slider with Low (25%) / Medium (60%) / Bright (100%) presets (`brightness`).
- **Sound & Volume**: `0–100%` slider with Mute / Quiet / Normal / Loud presets, plus tap-speaker-icon quick mute toggle (`volume`).
- **Sleep Mode**: Toggle AMOLED sleep / wake (`sleep_mode`).
- **Bilingual & Dark Mode**: Automatic Chinese / English i18n (`src/i18n/`) and full light / dark theme tokens in `src/app.less` (`:root` and `:root[theme='dark']`).

### Build & Preview

```bash
cd source/miniapp
npm install
npm start       # local web preview
npm run build   # production build -> dist/tuya (--no-sourcemap, ~0.88 MB)
```
