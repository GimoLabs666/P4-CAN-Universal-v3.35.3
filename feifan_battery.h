// ─────────────────────────────────────────────────────────────
// 电池状态（BMS 只读解析）—— 首页电池卡的数据源
//
// 报文定义来自公开发布的 Tesla Model 3/Y DBC：
//   joshwardell/model3dbc  →  Model3CAN.dbc
//
//   0x292 (658) ID292BMS_SOC   8 bytes
//       SOCmin292  0|10@1+  0.1  %
//       SOCUI292  10|10@1+  0.1  %
//       SOCmax292 20|10@1+  0.1  %
//       SOCave292 30|10@1+  0.1  %   ← 用于显示（平均 SOC）
//   0x33A (826) ID33AUI_rangeSOC
//       UI_Range      0|10@1+  1  mi  ← 用于续航（换算 km）
//       UI_idealRange 16|10@1+ 1  mi
//       UI_SOC       48|7 @1+  1  %   ← SOCave 缺失时的兜底
//
// 安全边界：本模块**只读**。不写任何 BMS 帧，不改 TX 闸门，
// 不参与任何注入决策；关闭电池卡也只是不显示，不影响解析。
//
// 位序：DBC 的 @1+（Intel / little endian）与现有 readBitsLE 语义一致，
// 但这里自带实现，避免依赖 vehicle_logic.h 的包含顺序。
// ─────────────────────────────────────────────────────────────
#pragma once
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#define FF_BATT_ID_SOC    0x292u
#define FF_BATT_ID_RANGE  0x33Au

struct FeifanBatterySnapshot {
  bool     socValid;
  bool     rangeValid;
  uint16_t socTenths;    // 0.1 %（SOCave292 原值）
  uint16_t rangeKm;      // UI_Range 由 mi 换算
  uint16_t uiSocPct;     // 0x33A UI_SOC（整数 %）
  uint8_t  socBus;       // 0=CAN A(BODY) 1=CAN B(CHASSIS) 2=CAN C(PARTY)
  uint8_t  rangeBus;
  uint32_t lastSocMs;
  uint32_t lastRangeMs;
  uint32_t socFrames;
  uint32_t rangeFrames;
  uint8_t  last292[8];
  uint8_t  last33A[8];
};

static volatile bool     ffBattSocValid = false;
static volatile bool     ffBattRangeValid = false;
static volatile uint16_t ffBattSocTenths = 0;
static volatile uint16_t ffBattRangeKm = 0;
static volatile uint16_t ffBattUiSoc = 0;
static volatile uint8_t  ffBattSocBus = 0xFF;
static volatile uint8_t  ffBattRangeBus = 0xFF;
static volatile uint32_t ffBattLastSocMs = 0;
static volatile uint32_t ffBattLastRangeMs = 0;
static volatile uint32_t ffBattSocFrames = 0;
static volatile uint32_t ffBattRangeFrames = 0;
static volatile uint8_t  ffBattLast292[8] = {0};
static volatile uint8_t  ffBattLast33A[8] = {0};
static portMUX_TYPE ffBattMux = portMUX_INITIALIZER_UNLOCKED;

static inline uint32_t ffBattBitsLE(const uint8_t *data, uint16_t startBit, uint8_t len) {
  uint32_t value = 0;
  for (uint8_t i = 0; i < len; ++i) {
    const uint16_t bit = (uint16_t)(startBit + i);
    if (data[bit >> 3] & (uint8_t)(1u << (bit & 7u))) value |= (1u << i);
  }
  return value;
}

// 只在 RX 任务上下文调用（非 ISR），三路总线可能跑在不同核心，故用临界区。
static inline void feifanBatteryObserve(uint8_t bus, uint16_t id, uint8_t dlc,
                                        const uint8_t *data, uint32_t nowMs) {
  if (data == nullptr || dlc < 8u) return;

  if (id == FF_BATT_ID_SOC) {
    const uint16_t raw = (uint16_t)ffBattBitsLE(data, 30, 10);   // SOCave292
    uint8_t copy[8];
    memcpy(copy, data, 8);
    portENTER_CRITICAL(&ffBattMux);
    memcpy((void *)ffBattLast292, copy, 8);
    if (raw > 0u && raw <= 1023u) {
      ffBattSocTenths = raw;
      ffBattSocValid = true;
      ffBattSocBus = bus;
      ffBattLastSocMs = nowMs;
      ++ffBattSocFrames;
    }
    portEXIT_CRITICAL(&ffBattMux);
    return;
  }

  if (id == FF_BATT_ID_RANGE) {
    const uint16_t rangeMi = (uint16_t)ffBattBitsLE(data, 0, 10);  // UI_Range
    const uint16_t uiSoc = (uint16_t)ffBattBitsLE(data, 48, 7);    // UI_SOC
    uint8_t copy[8];
    memcpy(copy, data, 8);
    portENTER_CRITICAL(&ffBattMux);
    memcpy((void *)ffBattLast33A, copy, 8);
    ffBattUiSoc = uiSoc;
    if (rangeMi > 0u && rangeMi <= 1023u) {
      ffBattRangeKm = (uint16_t)(((uint32_t)rangeMi * 1609u + 500u) / 1000u);
      ffBattRangeValid = true;
      ffBattRangeBus = bus;
      ffBattLastRangeMs = nowMs;
      ++ffBattRangeFrames;
    }
    // 没有 0x292 时用 UI_SOC 兜底，只有合理值（1..100）才接受。
    if (!ffBattSocValid && uiSoc > 0u && uiSoc <= 100u) {
      ffBattSocTenths = (uint16_t)(uiSoc * 10u);
      ffBattSocValid = true;
      ffBattSocBus = bus;
      ffBattLastSocMs = nowMs;
    }
    portEXIT_CRITICAL(&ffBattMux);
    return;
  }
}

static inline FeifanBatterySnapshot feifanBatterySnapshot() {
  FeifanBatterySnapshot s;
  portENTER_CRITICAL(&ffBattMux);
  s.socValid = ffBattSocValid;
  s.rangeValid = ffBattRangeValid;
  s.socTenths = ffBattSocTenths;
  s.rangeKm = ffBattRangeKm;
  s.uiSocPct = ffBattUiSoc;
  s.socBus = ffBattSocBus;
  s.rangeBus = ffBattRangeBus;
  s.lastSocMs = ffBattLastSocMs;
  s.lastRangeMs = ffBattLastRangeMs;
  s.socFrames = ffBattSocFrames;
  s.rangeFrames = ffBattRangeFrames;
  memcpy(s.last292, (const void *)ffBattLast292, 8);
  memcpy(s.last33A, (const void *)ffBattLast33A, 8);
  portEXIT_CRITICAL(&ffBattMux);
  return s;
}
