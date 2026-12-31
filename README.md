# NiNi SlimeNRF Receiver 固件

> 基于 SlimeNRF 生态的 nRF52833 接收器（dongle/hub）固件 —— ESB 协议、USB HID、三共阴 LED、ESB OTA。

[预编译固件见 Releases](https://github.com/mingyuefenglou/SlimeVR-Receiver-nRF/releases) ｜ 配套 [Tracker 固件](https://github.com/mingyuefenglou/SlimeVR-Tracker-nRF) ｜ [Bootloader](https://github.com/mingyuefenglou/Adafruit_nRF52_Bootloader)

[![build](https://github.com/mingyuefenglou/SlimeVR-Receiver-nRF/actions/workflows/workflow.yml/badge.svg?branch=main)](https://github.com/mingyuefenglou/SlimeVR-Receiver-nRF/actions/workflows/workflow.yml)
![NCS](https://img.shields.io/badge/NCS-v3.4_LTS-00A9CE)
![MCU](https://img.shields.io/badge/MCU-nRF52833-333333)
![license](https://img.shields.io/badge/license-Apache--2.0_/_MIT-lightgrey)

## 特性

| 模块 | 说明 |
|---|---|
| **协议** | SlimeVR ESB 接收（多 tracker 汇聚）· 远程命令（校准 / fusion reset / PING）· USB HID · tracker 事件订阅 · TDMA 槽位偏移监测 · ESB OTA（给 tracker 升级 + 自升级） |
| **LED** | 三通道并行（`CONFIG_NINI_LED_DAILY`）：绿=在岗起伏（与 tracker 同形同相）、蓝=通讯域（配对 / 在线 / 离线灭）、红=异常；全彩确认；`ledbright` / `ledmap` 运行期可调 |
| **升级** | ESB OTA + UF2 双路；配套 BL 多重加固（断电不卡 BL、误触发自愈）+ 崩溃后 60s 兜底自动回 APP |
| **工具** | Python 工具链（数据采集、远程命令 `hid_cmd.py`、OTA）· console 调参 |

fork 专属功能须 tracker / receiver / host 工具**版本配套**使用。

## 分支说明

| 分支 | 用途 |
|---|---|
| `main` | **主分支**——稳定发布线，上板验证通过的版本；日常刷机和 Releases 都从这里出 |
| `NiNi_Slime_5883` | **开发分支**——板级定制与功能开发在这里提交，上板验证后合入 `main` |
| `nini-integrated` | **集成分支**——「上游 jiting 最新 tip + 我方功能」的集成工作线；跟进上游更新时先在这里集成验证。目前与 `main` 同一提交 |
| `dev` | jitingcn 上游镜像（只读，不在此开发）——比对差异、跟进上游修复 |
| `bak/old-nini-5883` | 旧线存档（2026-12 集成线合入前的开发线终点，只读） |

开发流程：日常在 `NiNi_Slime_5883` 提交 → 上板验证 → 合入 `main` 发布；上游更新走 `nini-integrated` 集成。

## 项目来源

本固件沿袭并致谢以下项目：

* [SlimeVR/SlimeVR-Tracker-nRF-Receiver](https://github.com/SlimeVR/SlimeVR-Tracker-nRF-Receiver) —— 官方上游
* [jitingcn/SlimeVR-Tracker-nRF-Receiver](https://github.com/jitingcn/SlimeVR-Tracker-nRF-Receiver) —— 本仓直接基底（dev @ 97f995aa，含远程命令、USB HID、ESB OTA、采集工具链、tracker 事件订阅、peer relay 等大量改进）

配套追踪器固件：[mingyuefenglou/SlimeVR-Tracker-nRF](https://github.com/mingyuefenglou/SlimeVR-Tracker-nRF)（协议特性需配套使用）。

## 主要差异（相对 jiting 上游）

* **板级**：新增板 `nini_slimevr_rx_uf2`（nRF52833、三共阴 LED、AT2401C 前端）；CI 构建矩阵加入本板
* **三通道灯语**：`CONFIG_NINI_LED_DAILY`（仅本板开启）——`led_nini.c` 整体替换上游 `led.c`，绿/蓝/红各自有仲裁与相位机、并行渲染；其它板不受影响
* **按键**：单击关机须全部 tracker 确认离线才全彩（20s 超时红双闪）；配对态单击 = 退出配对；按住期间蓝灭 + 绿快闪
* **console**：`ledbright` / `ledmap`（NVS 持久化）
* **换信道迁移（H1b0+，开发线）**：自研 `nini_channel` 迁移事务引擎——固定 3 秒通告、真实 commit、原 roster 恢复、10 秒恢复判据（当前拍 `ready_mask` 覆盖 `required_mask` 即通过，不受 `eligible`/`cap_pending`/`layout_epoch` 瞬态误伤）、POSTCHECK 10 个 0.9–1.8s 有效区间（滑动跳过瞬态、累计无效 >3s 或墙钟 >20s 才回滚、每台 required ≥9 区间命中、聚合丢包 >20% 回滚）、回滚四元组由最初存储字节 `old_stored` 重建（默认 0xFF→CLEAR、显式 84→SET 84、ch0 128→SET ch0 wire 0、显式 52→SET 52；回滚豁免 roster 取消，登记失败按 200ms 重试、5s 预算）、根因 `root_result` 跨回滚/恢复保留、取消来源 `cancel_origin`、APPLY_WAIT/ROLLBACK_APPLY 4s 看门狗与迟到物理 commit 补监管、仅硬件 fault 进 `RADIO_FAULT`（`off` 可清，无软件永久锁死）。**迁移队列与 relay 协调（v30）**：真实迁移与排队等待期间暂停 relay AUTO（`nini_relay_auto_pause`；`relay_user_mode` 不变、不关闭 relay），释放后沿用既有 4s native 重入栅栏；手动 `relay force` 被尊重（迁移立即拒绝并提示 `relay force active`，不排队）。软忙拒绝（`RELAY_GUARD`/`CAP_PENDING`/`RADIO_OP_BUSY`/`MASK_TRANSIENT`/`ROSTER_CHANGED`/`INELIGIBLE` 且非 force）进入瞬态排队：每 400ms 重采现场重试、最长 20s，期间只打印一条 `NINI defer: queued/starting/aborted/timeout` 摘要，不刷 `NINI reject:`，真实事务仍只在终态打印唯一 `NINI result:`；`channelauto off` 可取消排队（`NINI defer: cancelled by off`）。硬拒绝（`OTA_RAW`/`TEST_ALL`/`HOME_MISMATCH`/`PAIRING`/`STATE_ACTIVE`/参数错等）立即失败。`channelauto status` 打印现场快照（排队时多一行 `defer`），`channelauto test [<0-100>|clearchannel]`/`send all channel` 同路径（`-EAGAIN` → HID `RCV_HID_ST_QUEUED=6` 同步 ACK，不武装异步 ACK，console/send 打印 `queued`/`Queued` 文本）；`channelauto test status|off|on`、`channelauto test off` 作为别名给出 Hint 并执行/解释，不再误报 Usage；空口协议（SET 0x0A / CLEAR 0x0B / CHANNEL_CONFIRM 0x37）与 3s 通告不变。无参 `channelauto test` 修复 ch0 二次 decode（目标 0→2）；活动期（含排队）`rssi_scan`/本机 `channel` 被软互斥闸拒绝；`esb_thread` 在任何 startup 结果前初始化迁移 worker。`stats` 输出里的 `Total TPS` 是全队合计（profile 1 每台 ~120fps，6 台约 ~720）；单台帧率看 `stats <seconds>` 的 `Tracker N` 行。自动判决（H1b1）与开机默认开启仍未启用（`channelauto on` 打印 ENOTSUP）；`relay layout` 日志 `reason=loss_ladder` 仅表示掩码变化走 loss 阶梯，`slot=16`/3151ms 为 relay 布局发布。
* **FEM**：AT2401C 由 MPSL Simple GPIO 驱动管理（CTX P0.17 / CRX P0.15，settle 2µs）；正常 ESB 收发与 `channel_apply` 不手工操作 PA/LNA，只有完全退出 ESB 的 raw RSSI 扫描使用专用 prepare/release

## SDK 与编译环境

`west.yml` 选定 [jitingcn/sdk-nrf](https://github.com/jitingcn/sdk-nrf) `v3.4-branch`（跟随分支；NCS v3.4 LTS 基）。构建需 **Zephyr SDK 1.0.1 GNU** + **Python 3.12**；CI 在 Ubuntu 24.04。

```bash
west init -l app
west update
export ZEPHYR_SDK_INSTALL_DIR=/opt/zephyr-sdk-1.0.1
west build -b nini_slimevr_rx_uf2 -d build -s app --sysbuild --pristine -- \
  -DBOARD_ROOT=$PWD/app
# 产物：build/app/zephyr/zephyr.uf2 / .hex / .elf
```

注：v3.4.0 起 `MPSL_FEM_GENERIC_TWO_CTRL_PINS_SUPPORT` 由 devicetree 兼容串自动推导（板 dts 已带 `radio-fem-two-ctrl-pins`），无需也不可在配置文件里手工赋值。

## 按键手势（SW0）

单击与连击管日常（关机 / 退出配对 / 进配对搜台），长按阶梯管两条罕用路径——**全清配对 = 按满 5s 松手，DFU = 按满 10s**；另有独立的开机按住路径。

| 手势 | LED 反馈 | 动作 |
|---|---|---|
| 单击（非配对态） | 下发关机后等待确认：全部 tracker 静默 ≥3s → 🌈 全彩三角 1.2s；20s 仍有 tracker 在通讯 → 🔴 红双闪 200/200 ×2 | **关机所有在线 tracker** |
| 单击（配对态） | 🟢 绿三角 1.2s | **退出配对模式**（不下发关机） |
| 2 连击 | 🟢 绿三角 1.2s | 退出配对模式 |
| 3 连击 | 🔵 蓝 20Hz 快闪接管 | 进入配对搜台（**不清已存 tracker**——掉线一台只重配这一台） |
| 4 连击及以上 | — | 无动作（仅日志） |
| 按住期间（任意时长） | 🔵 蓝立即灭，🟢 绿 150ms 快闪、每秒重复一次；松手蓝自动恢复 | — |
| 长按 5s~10s · **松手** | 松手 🟢 绿三角（顶格） | **全清配对（NVS）**（清空全部已存 tracker，慎用） |
| 长按**满 10s** | — | **进 UF2 DFU**（到点即进，无需松手） |
| 开机时按住 >1s | 🟢 绿 500/500 快闪预告 | — |
| 开机时按住满 5s | 🟢 绿三角（顶格） | 全清配对（救援路径；1s~5s 内松手 = 按普通开机处理） |

连击触发条件：序列中每次按压均 <5s，**末次松手后 1s** 结算动作。

DFU 三入口：①本表「长按满 10s」②**插电时按住按键**（BL 层兜底：60s 无 USB 写入自动回 APP，误触发可自愈）③console `dfu`。

## LED 状态指示（三通道）

console 命令（重启保持）：

| 命令 | 作用 |
|---|---|
| `ledbright` | 查看全局亮度 |
| `ledbright 0-100` | 全局亮度=**全域最大亮度**（0=全灭，一改全改）。所有灯效输出都受它缩放、任何图案都不会超过它；**默认 80%** |
| `ledmap` | 查看 LED 绑定：物理位 LED1/2/3 各是什么色 |
| `ledmap LED1 R LED2 G LED3 B` | 全量指派（三位须为 R/G/B 各一次，重复直接拒绝） |
| `ledmap LED1 R` | 单点=交换语义：LED1 与当前占 R 的位对调 |
| `ledmap reset` | 回板默认 LED1=R LED2=G LED3=B |

**LED 绑定（`ledmap`）**：本板默认引脚映射 **红=P0.30（pwm0 通道 1）、绿=P0.28（通道 0）、蓝=P0.29（通道 2）**，共阴 LED、GPIO 经 1kΩ 限流。换用不同色序的灯用 `ledmap` 改路由即可、免重编，重启保持。

**灯语**：绿=供电在岗、蓝=通讯域、红=异常独占。receiver 的在岗绿起伏是整个网络的**相位主钟**——同网 tracker 的工作绿与它同形同相，两端同时起伏 = 链路活着。

| 状态 | 灯 | 表现 |
|---|---|---|
| 开机 | 🟢 绿 | 常亮 1.2s |
| 在岗（一切状态的底） | 🟢 绿 | 起伏 20s：1.2s 升 + 1.2s 降 @0s（峰满刻度）——与 tracker 工作绿同形同相 |
| 配对模式中（含全新机开机自动搜台） | 🔵 蓝 | **20Hz 快闪**（25ms 亮/25ms 灭），连续不被打断——此时绿在岗起伏让位 |
| ≥1 台在线（6s 内有数据/PING 证据） | 🔵 蓝 | **常亮**，亮度随在线台数 1→10 渐亮（50%→95%） |
| 离线（非配对、无在线设备） | 🔵 蓝 | **灭** |
| 蓝绿交替 | — | 在线态每 20s 让位一次：蓝渐暗（18.3–19.5s）→ 黑 0.5s → 绿起落（0–2.4s）→ 黑 0.5s → 蓝渐亮（2.9–4.1s）——两灯不同时亮、不混色；配对快闪与全彩类不参与 |
| 按住 SW0 | 🟢 绿 | 蓝/红立即灭，绿 150ms 快闪、按住期间每秒一次；松手蓝恢复 |
| 配对中每命中一台 | 🌈 全彩 | 三角 1.2s（渐亮渐灭） |
| 单击关机确认 | 🌈 全彩 / 🔴 红 | 全部 tracker 静默 ≥3s → 全彩三角 1.2s；20s 超时 → 红双闪 200/200 ×2 |
| 退出配对（配对态单击 / 2 连击） | 🟢 绿 | 三角 1.2s（峰 70%） |
| 全清配对（5s 松手 / 开机按住 5s） | 🟢 绿 | 三角 1.2s（顶格） |
| 故障（连接错误位置位） | 🔴 红 | **常亮**（蓝绿强制取消） |
| 断电 / 重启 | 🌈 全彩 | 渐灭约 1s，自清不粘滞 |

## Raw collection metadata

Update the tracker firmware, receiver firmware, and collector together for
on-demand metadata repair. New collection sessions reserve their first five
seconds for metadata/calibration packets before transmitting raw samples.
Metadata is no longer resent every minute. Calibration repairs use the same
snapshot captured at session start; restart collection to capture new calibration.

During single or batch collection, the receiver holds the published loss-ladder
level and cancels unpublished ladder changes. This controller measures the normal
fusion stream, not raw capture loss. Genuine tracker joins/leaves still update
membership and may change the layout; normal loss adaptation resumes after capture.

Batch raw stream packets use NoACK without hardware retries, so a retry cannot
overrun the slot reserved for one sample. Metadata, calibration, PING, and reliable
single-target collection retain their ACK behavior. Batch loss remains possible
at admission, radio, or USB stages; the collector's sequence-gap percentage does
not identify the failing stage by itself.

The web analyzer needs its receiver **control** connection as well as its data
connection to request missing metadata. The Python HID/CDC collectors can discover
the command HID interface with the same receiver serial number. If discovery is
unavailable, pass `--control-port <console-port>` to either collector. For CDC this
is the receiver console port, **not** the raw-data CDC port. Collectors warn when
no control connection is available; receiving data alone cannot repair losses.

Repair requests are rate-limited and stop once all sections and temperature-table
chunks have arrived. Meta files retain `tcal_declared_points` and `tcal_complete`;
incomplete temperature tables are not exported as valid `gyro_tcal` tables.

For manual repair, use the receiver console:

```text
collectmeta <tracker_id> <mask> <chunk>
```

The decimal mask combines: `1` basic metadata, `2` accelerometer calibration,
`4` magnetometer calibration, `8` gyroscope calibration, `16` temperature-table
state, and `32` temperature-table points. Chunk indices are zero-based, with two
points per chunk; `255` requests all chunks. For example, `collectmeta 3 32 7`
requests only chunk 7 from tracker 3, and `collectmeta 3 63 255` requests everything.
Control HID opcode `223` carries the same three bytes: tracker ID, mask, chunk.

## Tracker events

Use matching tracker, receiver, and host-tool versions. The main HID interface
supports an explicit, device-wide event subscription; raw-data HID is a separate
interface. From this repository:

```sh
uv run scripts/hid_cmd.py events-watch all
uv run scripts/hid_cmd.py events-watch all --out capture.jsonl
uv run scripts/hid_cmd.py events-watch all --no-log
uv run scripts/hid_cmd.py events-watch 0 --kinds tracker-rest,fusion-rest,button
uv run scripts/hid_cmd.py send --watch-calibration 0 calibrate
uv run scripts/hid_cmd.py send --watch-calibration 0 mag cal
uv run scripts/hid_cmd.py send --watch-calibration 0 sens auto z 5
```

`events-watch` emits one JSON object per event. Available kind filters are
`calibration`, `tracker-rest`, `fusion-rest`, `power`, and `button`; all are
enabled by default. The client renews its 15-second lease every five seconds and
attempts to unsubscribe on Ctrl-C. A new subscription can receive fresh current
rest snapshots, but does not replay previous button actions, power notices,
or calibration results. The lease is device-wide, not a multi-client router.

By default, `events-watch` mirrors its JSON lines to
`tracker-events-YYYYMMDD-HHMMSS.jsonl` in the current directory. `--out PATH`
selects an append-only file; `--no-log` keeps terminal output only. These options
are mutually exclusive. File status and errors go to stderr.
The background writer flushes each record and drains queued records before
closing on normal exit; slow storage can delay process exit after HID closes.
Write failures are reported while terminal watching continues.
`send --watch-calibration` remains terminal-only.

`send --watch-calibration` subscribes before sending a supported calibration
command and associates its user-origin `ACCEPTED` operation with the resulting
`END`. Put this option before the target, as shown above. Do not start a second
calibration of the same kind on the same tracker from another operator while
watching: this protocol has no request token for disambiguating that case.
Command ACK means receipt, not successful calibration. Receiver `UNKNOWN`
observations do not finish the watch or automatically retry calibration.

Events are bounded and best-effort. Three copies at most are not a delivery
guarantee, and sequence gaps are not an RF-loss or missed-click counter.
Calibration `SUCCESS` at `APPLIED` describes live coefficients, not proof of
flash persistence. Silence produces a receiver observation with `UNKNOWN`, not
a fabricated tracker failure. Rest states are coalesced current observations,
not a complete edge history; fusion not detecting rest does not mean motion.
Button `count_exact=false` with `count=255` means at least 255 recognized
presses.

Power phases are `WILL_WOM`, `WILL_SHUTDOWN`, `BOOT`, `WAKE`, `WILL_REBOOT`,
`WOM_CANCELLED`, and `WATCHDOG_RESET`. Startup notices are delayed three seconds;
`WAKE` identifies a hardware SYSTEMOFF wake, not a specific GPIO. Watchdog
reporting uses the current boot's hardware reset cause, not a historical
retained failure channel. `WILL_WOM` is queued at least five seconds before
sleep; interruption cancels the reversible request and sends `WOM_CANCELLED`.
Normal shutdown/reboot gives its notice a bounded 500 ms transmission
opportunity before teardown, without waiting for proof of delivery.

An impending-power notice does not mark a tracker asleep/offline or invalidate
its calibration/rest observations. On calibration silence, a relevant preceding
WOM/shutdown intention can supply `POWER_DOWN`, or a reboot intention `RESET`,
as the reason of a receiver `UNKNOWN` observation. This inference expires after
20 seconds from the first notice, is not extended by repeats, and is withdrawn
by cancellation or superseding activity/session evidence. Reordered old notices
cannot rearm a cancelled intention. These reasons do not prove the transition
completed; rest observations retain their own domain-specific details. A delayed
`BOOT`/`WAKE` does not erase observations already received in the same session.

## 许可

沿袭上游 Apache-2.0 / MIT 双许可，见 `LICENSE-APACHE` / `LICENSE-MIT`。
