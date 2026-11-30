// ─────────────────────────────────────────────────────────────
// TLSSC 免重启（TLSSC anti-restart）—— 「更多功能」里的一个独立开关
//
// 要解决的问题
// ------------
// TLSSC 恢复（vehicle_logic.h 的 doInjectTlsscRestore）只做一件事：
// 收到车自己发的 0x331 DAS_autopilotConfig → 把 byte0 低 6 位改成
// 0x1B（SELF_DRIVING）→ 原帧照发 + 我们再补一份改过的。
//
// 这是「车发一帧、我们改一帧」的旁路改写，不是主动造帧。而车机（MCU）
// 只在自己启动时读一次 DAS 配置并锁存：如果那一刻总线上还没有被改过的
// 0x331，车机就锁存「封禁」，必须人工重启车机让它重读 —— 于是每轮上电
// 都要捅一次，这正是用户抱怨的那个现象。上游 Flipper 项目的文档也把
// TLSSC Restore 直接标成 "Triggers MCU reboot"。
//
// 本开关做的事情
// --------------
//   1) 把「上一次成功补丁过的 0x331 载荷」缓存到 NVS（每个上电周期最多
//      写一次，避免频繁擦写）。断电后仍在，下一轮上电即可用。
//   2) 每次上电（CAN B 就绪）后开一个 60 秒窗口，以 10 Hz 把这条缓存帧
//      补发回总线 —— 不等车先发。这样车机在启动读配置的任何时刻，总线上
//      都已经有一条 SELF_DRIVING 的 0x331。
//   3) 一旦车自己开始发 0x331（2 秒内有新鲜帧），立刻停手，回到原来的
//      「跟随原厂 + 读改重发」模式，不跟真帧抢总线。
//   4) 窗口到期或补发次数到上限就彻底停手，不会无限期造帧。
//   5) 开关默认开启；v3.29.3-nr2 起换新 NVS key，旧版升级后也是开启，
//      用户随时可以在页面里关掉（关掉后的状态同样持久化）。
//
// 边界与安全
// ----------
//   · 只在「被封车辆」+「TLSSC 恢复」都打开时才动作。少了任何一个都
//     直接返回，绝不替用户决定去改 DAS 配置。
//   · 只走 CAN B（chassis / VH），与 0x331 的原生路由一致。
//   · 过和普通注入一样的闸门：TX 屏障、管理员挂起、USB 被动、epoch。
//   · 没有缓存帧（首次使用）时什么都不发，页面显示「等待首帧」，
//     不做无依据的合成帧。
//   · 所有发送失败只计数，不阻断 CAN 任务。
// ─────────────────────────────────────────────────────────────
#pragma once

#define FEIFAN_EAP_NR_NS      "feifan"   // 与 feifan_api.h 同一个命名空间
// v3.29.3-nr2 起默认开启。换新 key 让旧版（默认关闭、NVS 里存过 eapNr=0）
// 升级后也拿到「开启」这个新默认；用户之后在页面里关闭仍会正常持久化。
#define FEIFAN_EAP_NR_KEY_ON  "eapNrOn"    // 开关本身（跨上电保持）
#define FEIFAN_EAP_NR_KEY_HEX "eapHex"     // 缓存的 0x331 载荷（hex，长度随帧）
#define FEIFAN_EAP_NR_KEY_LEN "eapHexLen"  // 缓存帧的精确 DLC（Model 3/Y 原生是 6，不是 8）

#define FEIFAN_EAP_NR_WINDOW_MS        60000u  // 每次上电的补发窗口
#define FEIFAN_EAP_NR_PERIOD_MS          100u  // 稳态补发周期 = 10 Hz
#define FEIFAN_EAP_NR_WAKE_PERIOD_MS      50u  // 唤醒前 5s 高频补发 = 20 Hz（抢占车机读配置那一刻）
#define FEIFAN_EAP_NR_WAKE_FAST_MS      5000u  // 唤醒高频率持续时长
#define FEIFAN_EAP_NR_MAX_FRAMES         600u  // 单次上电最多补发帧数
#define FEIFAN_EAP_NR_STOCK_FRESH_MS    2000u  // 车自己在发「且我们的 echo 真发成功」时才让位
#define FEIFAN_EAP_NR_IDLE_REARM_MS     6000u  // 整条 CAN B 静默 >=6s 后恢复 = 睡着了又醒，重开窗
#define FEIFAN_EAP_NR_STOCK_GAP_MS      6000u  // 0x331 静默 >=6s 后恢复 = 车机重启过，重开窗

static volatile bool eapNrEnabled = true;       // 开关（NVS 持久化，默认开启）
static uint8_t eapNrFrame[8] = {};              // 缓存的那条 0x331（已补丁）
static volatile uint8_t eapNrFrameLen = 0;
static volatile bool eapNrFrameValid = false;
static volatile bool eapNrPersisted = false;    // 本轮上电是否已写过 NVS
static volatile uint32_t eapNrStockRx = 0;      // 收到的车端 0x331 帧数
static volatile uint32_t eapNrStockMs = 0;      // 最近一次车端 0x331 的时刻
static volatile uint32_t eapNrReplayOk = 0;
static volatile uint32_t eapNrReplayFail = 0;
static volatile uint32_t eapNrReplayBusy = 0;   // TX 屏障锁被别的注入占用（让位，非真失败）
static volatile uint32_t eapNrReplaySkip = 0;   // 因门控/缺数据跳过的周期数
static volatile uint32_t eapNrLastReplayMs = 0;
static volatile int16_t eapNrLastErr = 0;   // esp_err_t 高字节非零（如 TIMEOUT=0x107），int8_t 会截断
static volatile uint32_t eapNrArmedMs = 0;      // 窗口起点（CAN B 首次就绪）
static volatile uint16_t eapNrBurst = 0;        // 本轮已补发帧数
// ── 唤醒重开窗 / 让位判定用的状态 ─────────────────────────────
// 这三个是「休眠唤醒后车机重启」这个病的直接药：光靠一次上电窗口不够，
// 车每次睡醒都是一次新的「车机启动读配置」，必须重新开窗。
static volatile uint32_t eapNrEpochSeen = 0;      // 上轮看到的 recovery epoch
static volatile uint32_t eapNrWakeCountSeen = 0;  // 上轮看到的 CAN B 唤醒计数
static volatile bool eapNrIdleLatched = false;    // 总线已进入长时间静默（等它恢复再开窗）
static volatile bool eapNrLastEchoOk = true;      // 上一次读改重发是否真的发出去了
static volatile uint32_t eapNrWakeRearms = 0;     // 因唤醒重开窗的次数（诊断用）
static volatile uint32_t eapNrGateRetryMs = 0;    // 上次「闸门未开」的时刻（节流重试，别刷假失败）

// ── NVS ───────────────────────────────────────────────────────
static void feifanEapNrLoad() {
  Preferences p;
  if (!p.begin(FEIFAN_EAP_NR_NS, true)) return;
  eapNrEnabled = p.getBool(FEIFAN_EAP_NR_KEY_ON, true);
  String hex = p.getString(FEIFAN_EAP_NR_KEY_HEX, "");
  const bool hasLenKey = p.isKey(FEIFAN_EAP_NR_KEY_LEN);
  const uint8_t savedLen = (uint8_t)p.getUChar(FEIFAN_EAP_NR_KEY_LEN, 0u);
  p.end();

  if (hex.length() >= 2 && hex.length() <= 16 && (hex.length() % 2) == 0) {
    uint8_t byteCount = (uint8_t)(hex.length() / 2);
    bool ok = true;
    for (uint8_t i = 0; i < byteCount; i++) {
      const char hi = hex[i * 2], lo = hex[i * 2 + 1];
      auto nib = [](char c) -> int8_t {
        if (c >= '0' && c <= '9') return (int8_t)(c - '0');
        if (c >= 'a' && c <= 'f') return (int8_t)(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return (int8_t)(c - 'A' + 10);
        return -1;
      };
      const int8_t a = nib(hi), b = nib(lo);
      if (a < 0 || b < 0) { ok = false; break; }
      eapNrFrame[i] = (uint8_t)((a << 4) | b);
    }
    if (ok) {
      if (savedLen >= 1u && savedLen <= byteCount) {
        byteCount = savedLen;               // 按保存时的精确 DLC 截断
      } else if (!hasLenKey && byteCount == 8u &&
                 eapNrFrame[6] == 0u && eapNrFrame[7] == 0u) {
        // 旧版没有长度键，还把 Model 3/Y 原生的 6 字节帧补 0 存成 8 字节。
        // 8 字节 DLC 的 0x331 会被车机在冷启动时整帧丢弃 —— 自动纠正回 6。
        byteCount = 6u;
      }
      eapNrFrameLen = byteCount;
      eapNrFrameValid = true;
    }
  }
  eapNrPersisted = eapNrFrameValid;  // 已从 NVS 读回，本轮不必再写同一条
  // 唤醒检测的基线：以上电那一刻的计数为准，之后任何变化都算一次「新的启动」。
  eapNrEpochSeen = 0;
  eapNrWakeCountSeen = canRecoveryWakeCount;
  eapNrIdleLatched = false;
  eapNrLastEchoOk = true;
}

// 每个上电周期最多写一次：0x331 的计数器每帧都变，逐帧落盘会把 flash 写废。
static void feifanEapNrPersistFrame() {
  if (eapNrPersisted || !eapNrFrameValid) return;
  if (eapNrFrameLen == 0u || eapNrFrameLen > 8u) return;
  char hex[17];
  const uint8_t len = eapNrFrameLen;      // 只写实际长度，不补 0 到 8 字节
  for (uint8_t i = 0; i < len; i++)
    snprintf(hex + i * 2, 3, "%02X", eapNrFrame[i]);
  hex[len * 2] = '\0';
  Preferences p;
  if (!p.begin(FEIFAN_EAP_NR_NS, false)) return;
  const size_t n = p.putString(FEIFAN_EAP_NR_KEY_HEX, hex);
  const size_t nl = p.putUChar(FEIFAN_EAP_NR_KEY_LEN, len);
  p.end();
  if (n > 0 && nl > 0) eapNrPersisted = true;
}

// ── 开关写入：落 NVS，重启后仍然是用户选的状态 ────────────────
// 这是「更多功能」里唯一一个跨上电保持的项 —— 它的全部意义就是
// 「以后每轮上电都不用人再点一次」，所以必须持久化。
static bool feifanEapNrSet(bool on, const char *&note) {
  note = "applied";
  Preferences p;
  if (!p.begin(FEIFAN_EAP_NR_NS, false)) {
    note = "nvs-open-failed";
    return false;
  }
  const size_t n = p.putBool(FEIFAN_EAP_NR_KEY_ON, on);
  p.end();
  if (n == 0) {
    note = "nvs-write-failed";
    return false;
  }
  eapNrEnabled = on;
  // 打开时重新开窗：用户在车上刚点开，应该立刻开始补发，而不是等下一轮上电。
  // 若本轮已经观察过 0x331（缓存里有 RAM 副本），顺手补一次 NVS，下次上电即可用。
  if (on && eapNrFrameValid && !eapNrPersisted) feifanEapNrPersistFrame();
  eapNrArmedMs = 0;
  eapNrBurst = 0;
  eapNrStockMs = 0;
  eapNrLastReplayMs = 0;
  eapNrLastEchoOk = false;   // 刚开窗：先交给补发，等 echo 真成功才让位
  return true;
}

// ── 车端 0x331 观察：记录「车确实在自己发」，并缓存补丁后的载荷 ──
// 由 can_runtime.h 的 CAN B 分发表调用（紧跟在 doInjectTlsscRestore 之后）。
// 注意：开关关着也要缓存（只写 RAM）。否则用户第一次打开时会因为「还没有
// 缓存帧」而白等一轮上电；关着时缓存不发任何帧，没有副作用。
static void feifanEapNrObserve331(const twai_message_t &f) {
  if (f.extd || f.rtr || f.data_length_code < 1) return;
  // Model Y L 的 0x331 字段语义未核实：不缓存、不落盘、不补发（与上游一致）。
  if (activeProfileIsYl()) return;
  eapNrStockRx++;
  const uint32_t now = (uint32_t)millis();
  const uint32_t prevStockMs = eapNrStockMs;
  eapNrStockMs = now ? now : 1u;
  // 0x331 静默 >=6s 后又出现 = 车机自己重启过。这恰好是「总线上必须有一条
  // SELF_DRIVING」的那个时刻，重新开窗。
  if (eapNrEnabled && prevStockMs != 0u &&
      (uint32_t)(now - prevStockMs) > FEIFAN_EAP_NR_STOCK_GAP_MS) {
    eapNrArmedMs = now ? now : 1u;
    eapNrBurst = 0;
    eapNrLastReplayMs = 0;
    if (eapNrWakeRearms != 0xFFFFFFFFu) eapNrWakeRearms++;
  }
  // 只缓存我们真正要用的形状：byte0 高 2 位保留、低 6 位强制 SELF_DRIVING。
  uint8_t patched[8] = {};
  const uint8_t n = f.data_length_code > 8 ? 8 : f.data_length_code;
  for (uint8_t i = 0; i < n; i++) patched[i] = f.data[i];
  patched[0] = (uint8_t)((patched[0] & 0xC0U) | 0x1BU);
  bool changed = (eapNrFrameLen != n) || !eapNrFrameValid;
  for (uint8_t i = 0; i < n && !changed; i++)
    if (eapNrFrame[i] != patched[i]) changed = true;
  if (changed) {
    for (uint8_t i = 0; i < n; i++) eapNrFrame[i] = patched[i];
    eapNrFrameLen = n;
    eapNrFrameValid = true;
    // 只有开关打开时才落 NVS；eapNrPersisted 保住了「本轮上电只写一次」。
    // 刻意不在 changed 时清 eapNrPersisted：0x331 载荷带滚动计数，每帧都在变，
    // 一旦每帧重置「已写」标志，就变成逐帧擦写 flash（上游那版正是这个写法）。
    if (eapNrEnabled) feifanEapNrPersistFrame();
  }
}

// ── 0x331 读改重发：TLSSC 恢复本体 ────────────────────────────
// 由 can_runtime.h 的 CAN B 分发表 case 0x331 调用。
// 上游语义（flipper-tesla-fsd / doInjectTlsscRestore）：车发一帧 0x331，
// 保留 byte0 高 2 位、把低 6 位强制成 0x1B（SELF_DRIVING 层级），再补发一份。
// 这是「TLSSC 恢复」真正起作用的那一半；上面的 NVS 缓存 + 上电窗口补发
// 只是让车机不必手动重启的加速器，不能替代它。
static volatile uint32_t eapNrRestoreTxOk = 0;
static volatile uint32_t eapNrRestoreTxFail = 0;
static volatile uint32_t eapNrRestoreSkip = 0;   // 准入未开 / 车端已是目标值

static void feifanEapNrHandle331(const twai_message_t &f) {
  // 记账 + 缓存（含 NVS），与两个前置开关无关，只写 RAM。
  feifanEapNrObserve331(f);

  if (!bannedCar || !tlsscRestoreEnabled) return;
  if (f.extd || f.rtr || f.data_length_code < 1) return;
  // 与上游一致：只对 Standard 3/Y 生效，Model Y L 的 0x331 字段语义未核实。
  if (activeProfileIsYl()) return;

  const uint8_t patched0 = (uint8_t)((f.data[0] & 0xC0U) | 0x1BU);
  if (patched0 == f.data[0]) { eapNrLastEchoOk = true; return; }  // 车端本来就是 SELF_DRIVING

  // 只要求 CAN_TX_FRESH_VH，不等 CAN3/PARTY。
  // 唤醒时 PARTY 起得最慢；若要求「两路都新鲜」，这条 echo 在关键的那几十秒
  // 会全部被闸门挡掉，于是总线上一条 SELF_DRIVING 的 0x331 都没有。
  // 另外不再用 twaiNonSummonAdmissionOpen() 挡它：0x331 与召唤互不相干，
  // 那属于「非召唤拥塞丢弃」，上游 v3.35.3.3 已明确取消。
  twai_message_t out = f;
  out.flags = 0;
  out.data[0] = patched0;
  const esp_err_t err = canTxTwaiTransmitWithMask(
      &out, canTxEpochSnapshot(), CAN_TX_FRESH_VH);
  if (err == ESP_OK) {
    eapNrRestoreTxOk++;
    eapNrLastEchoOk = true;
  } else {
    eapNrRestoreTxFail++;
    eapNrLastEchoOk = false;   // echo 没真发出去：让补发立刻接管，绝不空等
  }
}

// ── 重开窗判定：epoch 变化 / 总线唤醒计数增加 / 静默结束 ───────
// 车每次睡醒都是一次「车机重新读配置」，窗口必须重开；否则只有上电那
// 60 秒有效，之后车机再启动就没人管了。
static void feifanEapNrMaybeRearm(uint32_t now) {
  bool rearm = false;

  const uint32_t epochNow = canTxEpochSnapshot();
  if (epochNow != 0u && epochNow != eapNrEpochSeen) {
    eapNrEpochSeen = epochNow;
    rearm = true;
  }
  const uint32_t wakeNow = canRecoveryWakeCount;
  if (wakeNow != eapNrWakeCountSeen) {
    eapNrWakeCountSeen = wakeNow;
    rearm = true;
  }
  // 静默锁存：进入静默只置位，「静默→恢复」这个跳变才消费一次。
  // 这样长时间静默不会反复重开窗，只有真正醒来的那一下算数。
  const uint32_t lastB = (uint32_t)lastCanBFrameMs;
  if (lastB != 0u) {
    const uint32_t gap = (uint32_t)(now - lastB);
    if (gap > FEIFAN_EAP_NR_IDLE_REARM_MS) {
      eapNrIdleLatched = true;
    } else if (eapNrIdleLatched) {
      eapNrIdleLatched = false;
      rearm = true;
    }
  }
  if (!rearm) return;

  const bool windowActive = eapNrArmedMs != 0u &&
      (uint32_t)(now - eapNrArmedMs) <= FEIFAN_EAP_NR_WINDOW_MS &&
      eapNrBurst < FEIFAN_EAP_NR_MAX_FRAMES;
  // 只有「窗口已经失效」才允许重开。
  // 窗口活跃期内，epoch / 唤醒计数的任何抖动都不重置 —— 否则车睡时
  // epoch 每秒都在变，会把 60 秒窗口和 600 帧上限无限续命，变成长期
  // 往 CAN B 泵帧（上游那版正是 windowActive 也重置，实车表现为
  // wakeRearms 每秒 +1）。车真醒时总线必然先静默 >6s，窗口早就过期了，
  // 那时才走这里重开。
  if (windowActive) return;

  eapNrArmedMs = now ? now : 1u;
  eapNrBurst = 0;
  eapNrLastReplayMs = 0;
  eapNrGateRetryMs = 0;
  // 新窗口刚开，还没证明 echo 发得出去：先让补发接管。
  eapNrStockMs = 0;
  eapNrLastEchoOk = false;
  if (eapNrWakeRearms != 0xFFFFFFFFu) eapNrWakeRearms++;
}

// ── 周期性补发：由 CAN B 任务的 service 段调用 ─────────────────
static void feifanEapNrTick() {
  const uint32_t now = (uint32_t)millis();
  feifanEapNrMaybeRearm(now);

  if (!eapNrEnabled) return;
  // 只对被封禁车 + 已开 TLSSC 恢复的场合有意义；少一个都不动手。
  if (!bannedCar || !tlsscRestoreEnabled) return;
  if (!activeCanBIsChassis()) return;
  if (!twaiReady || canTxAdministrativeHold || canUsbPassive()) return;
  // 刻意不再要求 p4CanAllRunning()：唤醒时 CAN3/PARTY 往往还没起来，
  // 要等三路全部 running 才补发，就等于在最需要补发的几十秒里一帧不发。
  // 0x331 只走 CAN B，只要 twaiReady + CAN_TX_FRESH_VH 满足就该动手。

  // 闸门未开时只每 100ms 重试一次，避免 CAN B 主循环把它刷成一串假失败。
  if (eapNrGateRetryMs && (uint32_t)(now - eapNrGateRetryMs) < 100u) return;

  if (eapNrArmedMs == 0) eapNrArmedMs = now ? now : 1u;
  if ((uint32_t)(now - eapNrArmedMs) > FEIFAN_EAP_NR_WINDOW_MS) return;
  if (eapNrBurst >= FEIFAN_EAP_NR_MAX_FRAMES) return;
  if (!eapNrFrameValid) { eapNrReplaySkip++; return; }

  // 让位条件：车在发「而且我们的 echo 真的发出去了」才让位。
  // 少了后半句就出事 —— 车一在发我们就停，可那会儿 echo 可能正被闸门挡着，
  // 结果两边都不发，总线上一帧 SELF_DRIVING 都没有。
  if (eapNrStockMs && eapNrLastEchoOk &&
      (uint32_t)(now - eapNrStockMs) < FEIFAN_EAP_NR_STOCK_FRESH_MS)
    return;

  // 唤醒后前 5 秒用 20 Hz 抢占，盖住车机读配置那一刻；之后回到 10 Hz。
  const uint32_t period =
      ((uint32_t)(now - eapNrArmedMs) < FEIFAN_EAP_NR_WAKE_FAST_MS)
          ? FEIFAN_EAP_NR_WAKE_PERIOD_MS
          : FEIFAN_EAP_NR_PERIOD_MS;
  if (eapNrLastReplayMs && (uint32_t)(now - eapNrLastReplayMs) < period) return;

  twai_message_t out = {};
  out.identifier = 0x331;
  out.extd = 0;
  out.rtr = 0;
  out.data_length_code = eapNrFrameLen;
  for (uint8_t i = 0; i < eapNrFrameLen; i++) out.data[i] = eapNrFrame[i];

  const esp_err_t err = canTxTwaiTransmitWithMask(
      &out, canTxEpochSnapshot(), CAN_TX_FRESH_VH);
  eapNrLastErr = (int16_t)err;
  if (err == ESP_ERR_TIMEOUT) {
    // TX 屏障锁被别的注入短暂占用（爆闪/AP/维护等），本周期让位。
    // 这不是「帧发不出去」：不推进节流时间戳、不计入 burst，下个周期自然重试。
    eapNrReplayBusy++;
    return;
  }
  if (err == ESP_ERR_INVALID_STATE) {
    // 闸门没开，典型是车还在睡、CAN_TX_FRESH_VH 未满足。
    // 这绝不是「帧发不出去」：不能计进 fail，更不能消耗 burst。
    eapNrReplaySkip++;
    eapNrGateRetryMs = now ? now : 1u;
    return;
  }
  eapNrLastReplayMs = now ? now : 1u;
  eapNrBurst++;
  if (err == ESP_OK) eapNrReplayOk++;
  else eapNrReplayFail++;
}

static String feifanEapNrConfigJson() {
  String j = "{";
  j += "\"enabled\":"; j += eapNrEnabled ? "true" : "false";
  j += ",\"prereq\":";  // 页面据此提示「还要开哪两个开关」
  j += (bannedCar && tlsscRestoreEnabled) ? "true" : "false";
  j += ",\"banned\":"; j += bannedCar ? "true" : "false";
  j += ",\"restore\":"; j += tlsscRestoreEnabled ? "true" : "false";
  j += ",\"cacheValid\":"; j += eapNrFrameValid ? "true" : "false";
  j += ",\"cacheLen\":"; j += String((unsigned)eapNrFrameLen);
  j += ",\"cacheHex\":\"";
  if (eapNrFrameValid) {
    for (uint8_t i = 0; i < eapNrFrameLen; i++) {
      char b[3];
      snprintf(b, sizeof(b), "%02X", eapNrFrame[i]);
      j += b;
    }
  }
  j += "\",\"stockRx\":"; j += String((unsigned long)eapNrStockRx);
  j += ",\"restoreTxOk\":"; j += String((unsigned long)eapNrRestoreTxOk);
  j += ",\"restoreTxFail\":"; j += String((unsigned long)eapNrRestoreTxFail);
  j += ",\"restoreSkip\":"; j += String((unsigned long)eapNrRestoreSkip);
  j += ",\"stockMs\":"; j += String((unsigned long)eapNrStockMs);
  j += ",\"replayOk\":"; j += String((unsigned long)eapNrReplayOk);
  j += ",\"replayFail\":"; j += String((unsigned long)eapNrReplayFail);
  j += ",\"replayBusy\":"; j += String((unsigned long)eapNrReplayBusy);
  j += ",\"replaySkip\":"; j += String((unsigned long)eapNrReplaySkip);
  j += ",\"burst\":"; j += String((unsigned)eapNrBurst);
  j += ",\"lastMs\":"; j += String((unsigned long)eapNrLastReplayMs);
  j += ",\"lastErr\":"; j += String((int)eapNrLastErr);
  j += ",\"lastErrName\":\"";
  // 0x107 = ESP_ERR_TIMEOUT（锁忙，已单列 busy）；0x103 = INVALID_STATE；
  // 0x10B = ESP_FAIL。页面直接显示名字，不再只给一个截断的数字。
  switch ((uint16_t)eapNrLastErr) {
    case 0: j += "OK"; break;
    case 0x107: j += "TX-busy"; break;
    case 0x103: j += "gate-closed"; break;
    case 0x10B: j += "send-failed"; break;
    default: j += "other"; break;
  }
  j += "\",\"profileOk\":"; j += (activeCanBIsChassis() && !activeProfileIsYl()) ? "true" : "false";
  j += ",\"lastEchoOk\":"; j += eapNrLastEchoOk ? "true" : "false";
  j += ",\"wakeRearms\":"; j += String((unsigned long)eapNrWakeRearms);
  // 窗口剩余秒数：页面据此显示「补发中 12s / 已结束」，比看 burst 直观。
  {
    const uint32_t nowMs = (uint32_t)millis();
    uint32_t left = 0;
    if (eapNrArmedMs != 0u &&
        (uint32_t)(nowMs - eapNrArmedMs) <= FEIFAN_EAP_NR_WINDOW_MS)
      left = (FEIFAN_EAP_NR_WINDOW_MS - (uint32_t)(nowMs - eapNrArmedMs)) / 1000u;
    j += ",\"windowLeft\":"; j += String((unsigned long)left);
    j += ",\"windowMs\":"; j += String((unsigned long)FEIFAN_EAP_NR_WINDOW_MS);
    j += ",\"maxFrames\":"; j += String((unsigned)FEIFAN_EAP_NR_MAX_FRAMES);
  }
  j += ",\"epoch\":\""; j += canTxEpochSnapshot() ? "live" : "boot";
  j += "\"}";
  return j;
}
