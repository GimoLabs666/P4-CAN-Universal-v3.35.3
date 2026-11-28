# P4-CAN Universal v3.35.3 · AMEN 定制版

基于上游 **P4-CAN Universal v3.35.3** 的定制分支，运行在 **ESP32-P4 + C6 + 3 × SN65HVD230** 三路 CAN 一体板上，服务于 Tesla Model 3 / Model Y（老款与焕新版）的本地功能解锁与状态监控。

面板为内嵌在固件里的单页 Web 应用（gzip 压缩后写入 flash），纯中文界面，手机连上板子热点即可打开。

---

## 与上游的主要差异

本分支在上游 v3.35.3 基础上做了以下改动，固件请用本仓库 `Releases` 里的 `P4-CAN-Universal-v3.35.3.ino.bin`。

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

**Web 面板**

- 设置页由 4 列宫格改为 iOS 设置风格的小图标列表：30 px 圆角彩色图标 + 标题 + 状态副标题 + 右侧 chevron，整行可点，每组分一张卡。
- 「显示」卡置顶：外观（跟随 / 浅色 / 深色）、刷新间隔（250 / 500 / 1000 ms），分段控件行式排布。
- 「快速开关」卡：ISA 抑制、驾驶员监控、S3XY 按键、LAB 菜单，iOS 拨杆行。
- 「封禁与恢复」卡：被封车辆、TLSSC 恢复，红卡红字，需二次确认。
- 修正设置项与二级面板错配（原「TLSSC 免重启」指向红绿灯控制面板），拆为「红绿灯控制」+「TLSSC 免重启」（跳转 `0x331` 所在页）。
- 全量中文化，含状态副标题运行时文案。

**TLSSC 免重启**

`feifan_eap_norestart.h`：上电后从第一帧起就把补丁过的 `0x331` DAS 配置铺在总线上，车机不再需要重启即可识别。仅在「被封车辆」+「TLSSC 恢复」都开启时生效。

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

## 刷写

**OTA（推荐）**：连上 `P4-CAN-xxx` 热点后

```bash
curl -X POST -F "firmware=@build/P4-CAN-Universal-v3.35.3.ino.bin" http://192.168.4.1/update
curl -X POST http://192.168.4.1/api/system/reboot
```

**USB**：`0x10000` 与 `0x490000` 双槽均写入同一包（app0 / app1 各 0x480000）。

## 免责声明

本项目为个人车辆上的本地实验性工具，改动的是车辆总线上的普通 CAN 帧。部分功能与 Tesla 的服务条款、当地法规存在冲突风险，**使用后果自负**；不当发帧可能造成车机异常、功能受限甚至车辆被封禁。请先在隔离总线的台架环境验证，再决定是否上车。

## 许可

GNU GPL v3 or later（`LICENSE`）。上游作者与各模块来源见 `README.upstream.md` 及文件头注释；本分支改动由 AMEN 维护。
