# pocket-tank

> 普通用户请直接查看 **[使用手册（docs/USER_GUIDE.md）](docs/USER_GUIDE.md)**（涵盖开机准备、养鱼操作、手机 App 配网与远程控制、多缸蓝牙联机、云端 OTA 与常见问题）。

本地移植 [Pocket Tank v0.4.4](https://github.com/mediacutlet/pocket-tank/releases/tag/v0.4.4)（`7cd249c`）。同一套源码支持 TUYA_T5AI_BOARD 的 3.5 英寸屏、Waveshare T5‑E1‑Touch‑AMOLED‑1.75 圆屏、NiceMCU T5 2.8 英寸 IPS，以及 ATK_T5AI_MINI_BOARD 7 英寸 RGB（MD0700R）。上游源码及非商业许可证见 `source/embedded/vendor/pocket-tank/`。

## 构建与上板

从项目根目录开始，在独立 SDK worktree 的 `feat/pocket-tank` 分支激活环境。四种板型的配置位于 `source/embedded/config/`，用 `tos.py config choice` 切换。

```sh
project="$PWD"
sdk="$project/.tuyaopen/sdk-worktree"
cd "$sdk"
source ./export.sh
cd "$project/source/embedded"
tos.py config choice -l
tos.py config choice -c WAVESHARE_T5AI_TOUCH_AMOLED_1_75
tos.py build
```

切换到 NiceMCU 用 `tos.py config choice -c NICEMCU_T5_2_8ISP`，切换到 ATK 7 英寸 RGB 用 `tos.py config choice -c ATK_T5AI_MINI_BOARD`。切回原板用 `tos.py config choice -c TUYA_T5AI_BOARD`，再运行 `tos.py build`。

| 板型配置 | `source/embedded/dist/` 下的 QIO 烧录包 |
|---|---|
| `TUYA_T5AI_BOARD` | `pocket-tank-TUYA_T5AI_BOARD_1.0.2/pocket-tank-TUYA_T5AI_BOARD_QIO_1.0.2.bin` |
| `WAVESHARE_T5AI_TOUCH_AMOLED_1_75` | `pocket-tank-WAVESHARE_T5AI_TOUCH_AMOLED_1_75_<ver>/pocket-tank-WAVESHARE_T5AI_TOUCH_AMOLED_1_75_QIO_<ver>.bin` |
| `NICEMCU_T5_2_8ISP` | `pocket-tank-NICEMCU_T5_2_8ISP_<ver>/pocket-tank-NICEMCU_T5_2_8ISP_QIO_<ver>.bin` |
| `ATK_T5AI_MINI_BOARD` | `pocket-tank-ATK_T5AI_MINI_BOARD_<ver>/pocket-tank-ATK_T5AI_MINI_BOARD_QIO_<ver>.bin` |

此 worktree 的 T5AI 平台基于 `5d1ec7d1`。`source/embedded/t5ai-psram.patch` 将 AP 通用 PSRAM 堆从 8.625 MiB 扩至 12.0625 MiB，为完整模型、KV 缓存与 RGB565 帧留出空间。当前 worktree 已应用该补丁。新检出可用 `git -C "$sdk/platform/T5AI" apply "$project/source/embedded/t5ai-psram.patch"` 恢复布局。

独立 SDK worktree 还包含微雪板 PWR 保存回调、NimBLE 中央角色、纯播音跳过无用 AEC/录音线程修正、OTA 状态回传和 FAT 同步修正。需要从干净 worktree 重建时，应用以下补丁。

```sh
git -C "$sdk" apply \
  "$project/source/embedded/waveshare-poweroff.patch" \
  "$project/source/embedded/t5ai-tank-link.patch" \
  "$project/source/embedded/t5ai-audio-speaker-only.patch"
git -C "$sdk/platform/T5AI" apply \
  "$project/source/embedded/t5ai-ota.patch" \
  "$project/source/embedded/t5ai-sd-sync.patch"
```

SDIO 挂载沿用 SDK 的 `examples/peripherals/sd`。四块板共用 SD 卡上的模型和 tokenizer，各自保存鱼缸状态和设置。微雪板、NiceMCU 和 ATK 板的存档分别以 `save-round-`、`save-nicemcu-`、`save-atk-` 开头。

1. 将 `source/embedded/build/sd-card/pocket-tank/` 整个目录复制到 FAT32 microSD 根目录。两份二进制也可从 [上游固定版本](https://github.com/mediacutlet/pocket-tank/tree/v0.4.4/model/out) 获取。
2. 用 Windows `tyutool_cli.exe list-ports --json` 确认目标板的端口，然后烧录相应的 `*_QIO_*.bin`。涂鸦板和微雪板的 CH342 A 口用于烧录及应用串口 CLI（`115200`），B 口以 `460800` 观察系统日志。NiceMCU 和 ATK_T5AI_MINI_BOARD 共用同一个 USB 串口（ATK 需在板载开关上切换烧录/日志），烧录前先关闭串口监视。
   也可以在 Chrome 或 Edge 打开 [TuyaOpen Web Serial](https://www.tuyaopen.ai/tools/web-serial)，选择 T5AI、板卡的下载串口和对应的 QIO 包。
3. 插卡启动。首次开缸按向导配置两条鱼，滑动字母轮或点箭头取名，再摆放气泡柱。已有存档会继续加载，未完成的开缸向导会重新显示。

## 离线操作

- 点水面投喂，点鱼查看状态卡。海绵和剪刀分别擦玻璃和修剪水草，点 `DONE` 收起工具。
- 点蜗牛、虾群、海胆、海马、螃蟹或章鱼可查看详情，用卡片上的箭头翻看。支持取名的生物会显示 `NAME`。螃蟹或章鱼找到沙币时，可点它举起的沙币，或从详情卡点 `COLLECT`。
- 从鱼的状态卡进入 `MORE`。这里能看成长、繁殖条件和里程碑，也能进入商店和设置。鱼出生后会显示迎新、取名和家族页面。
- 商店里购买可摆放的装饰后，拖动调整位置，用层次按钮调整前后，再点 `DONE`。想改位置时，从该装饰的详情选择 `MOVE`。
- 设置中可调屏幕亮度、音量、自动投喂、图形质量和暗角。点 `MORE` 可进入触控校准、当前鱼缸重置和软件重启。
- 里程碑页的 `MY TANKS` 可创建、切换、命名和摆放多个鱼缸，出售闲置鱼缸需长按确认。换缸前会保存当前鱼缸和钱包，并用 microSD 上的日志恢复中断的操作。
- 在 `MY TANKS` 的鱼缸库里选择水母缸主题，或翻到第二页购买食人鱼缸和小鱼群缸。创建后点缸卡的 `SWAP IN` 进入。实验缸顶部的 `MY TANKS` 可切回普通鱼缸。
- NiceMCU 使用 320×240 横屏，ATK_T5AI_MINI_BOARD 使用 800×480 RGB 横屏（MD0700R + GT911 触控）；两块板均通过亮度滑杆软件调暗画面，息屏时关闭 GPIO 背光。
- 微雪板显示电池电量、估算电压和充电状态，低电量时提醒。用 `ROTATION` 锁定当前显示方向。长按 `PWR` 会先尝试保存，再释放电源使能。
- 从 `SETTINGS → MORE → TANK LINK` 直接进入联机（最多支持 6 台设备自动协商主/从角色，并通过 BLE 星型多连接与中继转发连通，无需手动选 `HOST`/`JOIN`，所有设备都会出现在 `NEARBY` 中）。连上后把邻缸并排放置，长按相邻侧的门箭头即可分别打开左门/右门；已连线状态下再进入 `TANK LINK` 会直接回到联机页。开门后鱼可互访并在 `VISITORS` 查看到访记录；点击鱼卡（或里程碑页鱼卡）上的 `GIVE` 可将鱼送给邻缸（对方确认后生效），点击开门旁的沙币图标可拨盘向邻缸转赠沙币。
- 短按开发板的用户键（涂鸦板 `USER`，微雪板和 NiceMCU `KEY`）或点设置中的 `SLEEP` 进入息屏休眠。USB 供电期间，点击屏幕或再按用户键唤醒。唤醒时按实际休眠时长推进鱼缸状态。

## 涂鸦云端、DP 与串口 CLI（微雪板）

微雪板（`WAVESHARE_T5AI_TOUCH_AMOLED_1_75`）默认启用涂鸦常驻云端连接（`source/embedded/src/pocket_tank_cloud.c`），支持：

- **配网与授时**：上电后通过 BLE / Wi-Fi AP 配网接入涂鸦云，在线后自动同步云端时间戳至板载 RTC。
- **云端 OTA 升级**：接收涂鸦平台固件升级推送，升级重启前自动保存鱼缸快照到 microSD，防止进度丢失。
- **自定义 DP 控制与上报**（与 `source/miniapp/` 面板双向同步）：

| DP ID | Code | 类型 | 读写 | 范围 / 说明 |
|---|---|---|---|---|
| `101` | `feed` | `bool` | `rw` | 远程投喂（下发 `true` 投放 3 颗鱼食，执行后回写 `false`） |
| `102` | `brightness` | `value` | `rw` | `5–100`（步进 `5`，单位 `%`），调节屏幕亮度并持久化 |
| `103` | `sleep_mode` | `bool` | `rw` | 息屏休眠 / 唤醒开关 |
| `104` | `battery_pct` | `value` | `ro` | `0–100`（单位 `%`），上报微雪板电池电量 |
| `106` | `volume` | `value` | `rw` | `0–100`（步进 `5`，单位 `%`），`0` 为静音并持久化 |
| `107` | `fish_count` | `value` | `ro` | `0–20`，上报当前鱼缸内鱼的数量（避开标准 DP `105`） |

- **A 口串口 CLI（`tal_cli`，115200）**：已集成授权与调试命令，包括 `auth` / `auth-read` / `auth-reset` / `read_mac`（设备授权码读写），以及 `cloud`、`tank`、`tanklink`、`netmgr`、`kv`、`mem`、`reset`、`start`、`stop`。
- **音频稳定性说明**：亮屏运行期间扬声器保持常开（仅在休眠、关机、切多缸或静音时关闭），配合 `t5ai-audio-speaker-only.patch` 跳过纯播音模式下无用的 AEC 与录音线程，避免内部 SRAM 紧张导致音频初始化或 SD 存盘失败。

## 离线时间与本地固件更新

`MORE → WI-FI AND CLOCK` 可以输入 Wi-Fi 密码并同步 UTC。连接成功后记录保存在设备闪存，离开页面时关闭 Wi-Fi。微雪板将同步结果写入板载 RTC，RTC 停振或失去有效时间时可再次同步。

`MORE → FIRMWARE UPDATE` 读取 FAT32 卡上 `pocket-tank/firmware.txt`。在项目根目录生成板卡对应的更新文件。例如微雪板的 SD 更新可用：

```sh
python3 source/embedded/tools/package_update.py \
  source/embedded/dist/pocket-tank-waveshare_1.0.0/pocket-tank-waveshare_UG_1.0.0.bin \
  /path/to/sdcard/pocket-tank
```

若要通过 Wi-Fi 下载，将同一个 UG 包放在局域网 HTTP 文件服务器上，并用 `--url http://<host>:<port>/<file>.bin` 生成清单。将清单放到 SD 卡，固件会连接上次使用的 Wi-Fi。清单中的板型、文件长度和 SHA‑256 用作校验依据。验证镜像和 Flash 回读通过后，点 `RESTART TO INSTALL` 交给 T5 引导程序安装。

## Layout

```
pocket-tank/
├── .tuyaopen/              # IDE + AI metadata (read by AI agents)
│   ├── project.json        # canonical project descriptor
│   ├── status.json         # lifecycle / build / flash state
│   └── architecture.json   # per-surface architecture
├── source/
│   ├── embedded/           # firmware, upstream sources and T5AI adapters
│   └── miniapp/            # Pocket Tank Ray.js control panel
├── tuyaopen.project.ini    # legacy human-readable mirror
└── README.md
```

## Surfaces

- **Embedded firmware** — `source/embedded/`.
- **Mini app (panel)** — `source/miniapp/`，基于 Ray.js 实现的口袋鱼缸控制面板（支持远程投喂、电量/鱼数量显示、亮度与音量/一键静音调节、息屏休眠、中英文双语及深浅双主题），详见 `source/miniapp/README.md`。
