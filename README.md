# P4-CAN Universal v3.35.3 · AMEN 定制版

基于上游 **P4-CAN Universal v3.35.3** 的定制分支，运行在 **ESP32-P4 + C6 + 3 × SN65HVD230** 三路 CAN 一体板上，服务于 Tesla Model 3 / Model Y（老款与焕新版）的本地功能解锁与状态监控。

面板为内嵌在固件里的单页 Web 应用（gzip 后写入 flash），纯中文界面，手机连上板子热点即可打开。

- 上游主项目：[06066060606060/P4can-universal-unlock](https://github.com/06066060606060/P4can-universal-unlock)（GPL-3.0）
- 本分支仓库：[AmenYang/P4-CAN-Universal-v3.35.3](https://github.com/AmenYang/P4-CAN-Universal-v3.35.3)
- 固件请用 `Releases` 里的 `P4-CAN-Universal-v3.35.3.ino.bin`

---

## 上游项目与致谢

这个固件 95% 的工作是别人做的。本分支只是在一个已经很完整的项目上加了几处修补，**所有 CAN 协议解析、车辆档案、注入框架、S3XY BLE、预热、面板骨架都来自上游**。

| 项目 | 作者 | 用途 | 许可 |
| --- | --- | --- | --- |
| [P4can-universal-unlock](https://github.com/06066060606060/P4can-universal-unlock) `v3.35.3` | [@06066060606060](https://github.com/06066060606060) | **主上游**：三路 CAN 框架、车辆档案、R79/0x3FD 注入、TLSSC、AP 相关全部功能、灯光模块、Web 面板骨架、zh-CN 翻译 | GPL-3.0 |
| [P4Can-automatic-shifting](https://github.com/kl79613/P4Can-automatic-shifting) `f3a16437`(2026-11-20) | [@kl79613](https://github.com/kl79613) | SmartShift 自动换挡：`automatic_shift/` 下的 `gear_shift_pure.h`、`gear_shift_policy_pure.h`、`gear_hint_v12_live_pure.h`、`gear_hint_display_runtime.h`（核心文件未改，只做了 TX 屏障与配置持久化适配） | 见上游仓库 |
| [espressif/esp-idf](https://github.com/espressif/esp-idf) `v5.5.5` → `9fd7cb7` | Espressif | `third_party/tinycrypt/` 的 ECC 修复（对应 [issue #19002](https://github.com/espressif/esp-idf/issues/19002)），带 sha256 记录见 `third_party/tinycrypt/UPSTREAM.json` | Apache-2.0 |
| [Arduino-ESP32](https://github.com/espressif/arduino-esp32) `3.3.12` | Espressif | 编译工具链与 `esp32p4` board 定义 | LGPL-2.1 / Apache-2.0 |

特别感谢上游作者把整套 Tesla CAN 逆向成果公开，这个板子上能跑的一切都建立在他们的工作上；也感谢 SmartShift 作者把换挡逻辑写成可移植的 pure 模块，才可能被集成进别的固件。

如果你觉得有用，请优先给上游项目点 star / 打赏：
- 上游赞助页：<https://tesla-mods.fkey.id/> ・ [PayPal](https://www.paypal.com/donate/?hosted_button_id=Q2YMMMJYTAPJE) ・ [Buy Me a Coffee](https://www.buymeacoffee.com/xbmod)
- 上游 Discord：<https://discord.gg/euPbYG8Npc>

---

## 与上游的主要差异

**首页（状态页）重做**

- 参照 companion App 的状态页：大标题「状态」+ 淡绿车辆卡（斜前方老款 Model Y 透明底车图）+ 4 张 tint 指标小卡 + 电池卡 + 车辆状态卡 + 行式快捷开关。
- 新增 BMS 真实数据接入（`feifan_battery.h`）：解析 `0x292`（SOCave）与 `0x33A`（UI_Range / UI_SOC），`web_api.h` 的 `homeFastSnapshotToJson()` 追加 `battery` 对象（含 `hex292` / `hex33A`），前端 `renderHomeFast` 渲染环图。收不到帧时降级为「未收到 0x292/0x33A」。

**灯光三条安全修复（重要）**

原实现会在 BODY 总线上把 SCCM 自己的 `0x249` 当模板改位再插帧，并以 100 ms 半周期抢注 `0x273`（车机 UI 帧）40 帧，实测触发连续 BIT error（`tx.identifier=585`、`tec=78`、`busErrors=16`、`arbLost=113`），导致车机黑屏重启。

修复方式（`feifan_lighting.h`）：

- 新增 `LIGHTING_FOLLOW_WINDOW_MS = 40u`，三处注入改为「收到原厂帧才配发一次令牌」（`stalkToken` / `vehicleToken` / `bodyToken`），不再无脑重发。
- `FfLightingState` 增加 `stalkRxSeq/stalkTxSeq/vehicleRxSeq/vehicleTxSeq/bodyRxSeq/bodyTxSeq/consecutiveTxFail`。
- `0x273` 增加 echo 过滤；发送连续失败 ≥ 3 次熔断回 `IDLE`。
- `0x3E9`（AP 远光补发 / 动态刹车灯）同样改为跟帧限流，删除原来的 `>=20 ms` 保底重发（那是 50 Hz 抢总线的原因）。

代价：远光爆闪跟 SCCM 约 5 Hz、雾灯跟车机约 1 Hz、远光补发约 10 Hz、动态刹车灯延迟 ≤ 100 ms。

**召唤被 DMS 抑制打断的修复（本分支核心修复）**

现象：锁车后手机召唤，APP 跳「已驻车 · 松开以停车」，车不动；关掉车机「设置 → 驾驶员监控」后连续成功。11-29 全天排查，最终确认根因在「驾驶员监控抑制」功能：

- 召唤期间车机会镜像一个「AP 激活」的 DAS 状态，DMS 抑制据此判为 active；
- R79 在召唤期被召唤门静默后，固件会走 `r79DmsOnlyTransmit()` 单独克隆一帧 `0x3FD mux1`，把 cabin-camera 位置成「驾驶员在监控」；
- 车把这帧读成「驾驶员干预」，报「巡航控制已禁用」，召唤中止。

修复（`vehicle_logic.h` 的 `r79DmsControlActive()`）：召唤会话或 P 挡停车期间直接返回 `false`，DMS 抑制整体不工作——既不叠加到 R79 帧，也不走 DMS-only 克隆帧。P 挡停车和召唤时车里本来没必要抑制提醒，行为无副作用。

同时保留了三处配套/防御改动：

- `r79TxDecisionPure()` 中「召唤确认」优先于「AP 标签」，且默认不发、仅在 AP 激活时发（减少 P 挡待机时 2 Hz 空发 `0x3FD` 与原车抢仲裁）。
- `r79FastReactiveGateOpen` 把 P 挡/召唤并入 `summonConfirmed`，召唤起步几秒内不发 R79。
- `injectTLSSC()` 在召唤期不注入（P 挡等红灯自动停功能本就不该工作），新增计数 `tlsscSummonShed`。

验证（2026-11-30 上午，驾驶员监控保持开启）：召唤 2/2 成功；`dmsNagEnabled=true / dmsNagActive=false / dmsOnlyTxOk=0 / dmsOnlyBlockedByR79=0`，即 DMS-only 路径一帧未发。改动前后的对照是「同条件必失败 → 必成功」。

**全局总开关（实验页）**

- 所有注入帧的唯一出口 `p4_can.h` 的 `p4CanSendFrame()` / `p4CanSendB()` 在参数检查后统一拦截，计入 `p4CanTxRejected[bus]`，诊断走 `P4_CAN_DIAG_TX(..., ESP_ERR_INVALID_STATE)`。
- NVS 持久化：namespace `master`，key `kill`；启动时串口打印 `MASTER KILL is ON (NVS)`。
- API：`GET/POST /api/features/master`（`?kill=0|1`），**不受 LAB 开关门控**。
- 入口只放「实验」页卡片首行「全部功能总开关」，首页与设置页不动。
- 语义：只拦 CAN 发送，Wi-Fi / 网页 / 诊断不受影响；TLSSC 恢复也会一起停；开启后召唤回到原厂行为。

**Wi-Fi 中继重连退避**

原来 STA 断开后固定每 15 s 调 `WiFi.begin()`，每次触发 2–3 秒全信道扫描，行驶中约 15–20% 时间射频在扫描。改为：

- 连续失败计数 `p4UpFailStreak`：15 s × 3 → 60 s × 3 → 300 s；
- 检测到已驻车（`p4UpVehicleParked()`）时上限压到 30 s，回家停车不用等 5 分钟；
- `/api/wifi/uplink` 新增 `failStreak / retryMs / parked` 字段。

**TLSSC 免重启**

`feifan_eap_norestart.h`：上电后从第一帧起就把补丁过的 `0x331` DAS 配置铺在总线上，车机不再需要重启即可识别。仅在「被封车辆」+「TLSSC 恢复」都开启时生效。

**Web 面板**

- 设置页由 4 列宫格改为 iOS 设置风格的小图标列表：30 px 圆角彩色图标 + 标题 + 状态副标题 + 右侧 chevron，整行可点，每组分一张卡。
- 「显示」卡置顶：外观（跟随 / 浅色 / 深色）、刷新间隔（250 / 500 / 1000 ms），分段控件行式排布。
- 「快速开关」卡：ISA 抑制、驾驶员监控、S3XY 按键、LAB 菜单，iOS 拨杆行。
- 「封禁与恢复」卡：被封车辆、TLSSC 恢复，红卡红字，需二次确认。
- 修正设置项与二级面板错配（原「TLSSC 免重启」指向红绿灯控制面板），拆为「红绿灯控制」+「TLSSC 免重启」（跳转 `0x331` 所在页）。
- 全量中文化，含状态副标题运行时文案。

---

## 硬件与接线

| 物理总线 | TWAI | TX | RX |
| --- | --- | --- | --- |
| CAN 1 BODY | TWAI 0 | GPIO20 | GPIO21 |
| CAN 2 CHASSIS | TWAI 1 | GPIO22 | GPIO23 |
| CAN 3 PARTY | TWAI 2 | GPIO26 | GPIO27 |

- 板子：ESP32-P4 + C6（32 MB flash），三路 SN65HVD230。
- 建议去掉每路 120 Ω 终端电阻、开到高速模式（见上游 README 图片）。
- GPIO 引脚可在面板「CAN GPIO」页改，改完重启生效；恢复出厂会清除该映射。

## 编译

Arduino-ESP32 3.3.12，本仓库实际使用的 FQBN：

```text
esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc
```

改前端后先生成内嵌头，再编译：

```bash
python tools/build_dashboard.py     # dashboard_source.html -> index_html.h（gzip）
arduino-cli compile --fqbn "esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc" --build-path build .
```

> 注意：不要用 `--output-dir` 输出到旧目录，它不会覆盖旧产物，容易把上一版刷进去。编译完核对 `build/*.ino.bin` 的时间戳。

全量编译约 20–30 分钟。当前发布包 Sketch 1,706,898 B，bin 1,707,600 B。

## 刷写

**OTA（推荐）**：连上 `P4-CAN-xxx` 热点后

```bash
curl -X POST -F "firmware=@build/P4-CAN-Universal-v3.35.3.ino.bin" http://192.168.4.1/update
curl -X POST http://192.168.4.1/api/system/reboot
```

**USB**：`0x10000` 与 `0x490000` 双槽均写入同一包（app0 / app1 各 0x480000）。

> 板子随车休眠断电。车睡着时 OTA 会失败（ARP 无记录），等车醒再推。

## 免责声明

本项目为个人车辆上的本地实验性工具，改动的是车辆总线上的普通 CAN 帧。部分功能与 Tesla 的服务条款、当地法规存在冲突风险，**使用后果自负**；不当发帧可能造成车机异常、功能受限甚至车辆被封禁。请先在隔离总线的台架环境验证，再决定是否上车。

本分支由 AMEN 维护，与上游作者无隶属关系；上游不对本分支的任何改动负责。

## 许可

GNU GPL v3 or later（`LICENSE`），与上游一致。分发本固件或其衍生作品时请保留同一许可，并保留上游版权声明与 `README.upstream.md`、各模块 `UPSTREAM.json` 里的来源记录。
