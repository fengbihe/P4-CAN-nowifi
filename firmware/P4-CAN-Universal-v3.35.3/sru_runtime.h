#pragma once
// ── SRU (sruOn) — 召唤距离解锁 · 运行时 ───────────────────────────────
// 机制（与原厂 deadman 无关，松手即停是原厂行为，本模块绝不触碰）：
//   1) 反应式换写：收到原厂 0x3DB（车认为的手机位置）时，抄下整帧模板，
//      只把 lat|lon 坐标段（bit 0..56）换成 0x309 车自己的 GPS，立即回发。
//      byte7 位置精度与 0x3DC 目标点帧完全不动。            → modified 计数
//   2) 心跳补发：10 Hz 持续重发「模板 + 最新车坐标」的 0x3DB，
//      让车一直认为手机就在旁边，30 m 门槛不再触发。        → hb 计数
//
// 发送条件（两条同时满足才发，走同一条 TX 屏障 canTxBarrierMutex）：
//   · 「5 s 内确实收到过原厂 0x3DB」（SRU_STOCK_FRESH_MS）
//   · 「车坐标是新鲜的」（SRU_CAR_FRESH_MS）
// 另有通用闸门：sruOn 开关、!YL、非 USB 被动、无管理员挂起、目标总线在线、
// 休眠期不灌帧（避免阻止整车休眠）。
//
// NVS：namespace "features" / key "sruOn"，断电保持（Reset Feature Settings
// 会与其它功能开关一起清零）。
//
// YL（Party + VH 布线）不支持改写：状态行写 unsupported，永不发送。
// 「35 m 自动接力」（0x399 leash + 0x3F8 SPR）实车 relayN=0 从未命中，
// 已整体撤除——本版没有该路径。

#include "sru_pure.h"

// ── 新鲜度 / 节拍 ────────────────────────────────────────────────────
static const uint32_t SRU_STOCK_FRESH_MS = 5000u;  // 「5 s 内收到过原厂 0x3DB」
static const uint32_t SRU_CAR_FRESH_MS = 3000u;    // 「车坐标是新鲜的」
static const uint32_t SRU_HB_PERIOD_MS = 100u;     // 10 Hz 心跳补发
static const uint32_t SRU_ACTIVE_MS = 500u;        // state=active 判定窗口
// 模板坐标合理性：|lat|≤90°、|lon|≤180°、非 (0,0)，且距车 ≤50 km。
// 实车实测（2026-12-06 日志）：0x3DB 同时出现在两条总线上——
//   CAN B/CHASSIS 上才是真正的 UI_phoneLocationStatus（手机真实坐标）；
//   CAN1/BODY 上是同 ID 的另一报文（负载解出来是 0~1° 的假坐标，2 Hz）。
// 不设这道闸的话，BODY 假帧会以 2 Hz 把 1 Hz 的真模板冲掉，心跳全部发错。
static const int32_t SRU_COORD_MAX_LAT_1E6 = 90000000;
static const int32_t SRU_COORD_MAX_LON_1E6 = 180000000;
static const uint32_t SRU_TEMPLATE_MAX_DIST_M = 50000u;

// ── 状态 ────────────────────────────────────────────────────────────
static portMUX_TYPE sruMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool sruOn = false;
static volatile uint32_t sruHbCount = 0;        // hb：心跳计数
static volatile uint32_t sruModifiedCount = 0;  // modified：已改写帧数
static volatile uint32_t sruTxFail = 0;
static volatile uint32_t sruSkipGate = 0;
static volatile uint32_t sruForeign3db = 0;  // 同 ID 异报文（BODY 假 0x3DB 等）
static volatile uint32_t sruLastHbMs = 0;

// 0x309 UI_locationStatus —— 车自己的 GPS（坐标来源）
static volatile bool sruCarValid = false;
static volatile int32_t sruCarLat1e6 = 0, sruCarLon1e6 = 0;
static volatile uint32_t sruCarMs = 0;

// 0x3DB UI_phoneLocationStatus —— 原厂手机位置（模板 + stockM 来源）
static volatile bool sruStockValid = false;
static volatile int32_t sruStockLat1e6 = 0, sruStockLon1e6 = 0;
static volatile uint32_t sruStockMs = 0;
static volatile uint8_t sruStockBus = 0xFFu;
static uint8_t sruStockData[8] = {};

// 0x3DC 目标点（只读，用于 goalM；绝不改动）
static volatile bool sruGoalValid = false;
static volatile int32_t sruGoalLat1e6 = 0, sruGoalLon1e6 = 0;

// ── NVS ─────────────────────────────────────────────────────────────
static void sruCfgLoad() {
  Preferences p;
  if (p.begin("features", true)) {
    // 无键时按编译期 CFG_SRU_DEFAULT（默认 1 = 烧录即开；本工程无 Wi-Fi，
    // 没有网页开关可点，必须上电自带）。
    sruOn = p.getBool("sruOn", CFG_SRU_DEFAULT != 0);
    p.end();
  } else {
    sruOn = (CFG_SRU_DEFAULT != 0);
  }
}

static bool sruApply(bool enabled) {
  if (!featureBoolPersist("sruOn", enabled)) return false;
  if (!canTxBarrierMutex) return false;
  if (xSemaphoreTake(canTxBarrierMutex, portMAX_DELAY) != pdTRUE) return false;
  sruOn = enabled;
  xSemaphoreGive(canTxBarrierMutex);
  return true;
}

// ── 状态行：unsupported / off / standby / active ─────────────────────
static bool sruSupported() { return !activeProfileIsYl(); }

static const char *sruStateName() {
  if (!sruSupported()) return "unsupported";
  if (!sruOn) return "off";
  const uint32_t now = (uint32_t)millis();
  const uint32_t last = sruLastHbMs;
  if (last != 0 && (uint32_t)(now - last) <= SRU_ACTIVE_MS) return "active";
  return "standby";
}

// 状态码（@DIAG 等数值通道用）：0=off 1=standby 2=active 3=unsupported
static uint8_t sruStateCode() {
  if (!sruSupported()) return 3;
  if (!sruOn) return 0;
  const uint32_t now = (uint32_t)millis();
  const uint32_t last = sruLastHbMs;
  return (last != 0 && (uint32_t)(now - last) <= SRU_ACTIVE_MS) ? 2 : 1;
}

// goalM：车到目标点（停车那刻≈0）；stockM：原厂手机距离。
// 坐标不全时返回 0xFFFFFFFF。
static uint32_t sruGoalMeters() {
  bool carValid, goalValid;
  int32_t carLat, carLon, goalLat, goalLon;
  portENTER_CRITICAL(&sruMux);
  carValid = sruCarValid;
  carLat = sruCarLat1e6;
  carLon = sruCarLon1e6;
  goalValid = sruGoalValid;
  goalLat = sruGoalLat1e6;
  goalLon = sruGoalLon1e6;
  portEXIT_CRITICAL(&sruMux);
  return (carValid && goalValid)
      ? sruDistanceMeters(carLat, carLon, goalLat, goalLon) : 0xFFFFFFFFu;
}

static uint32_t sruStockMeters() {
  bool carValid, stockValid;
  int32_t carLat, carLon, stockLat, stockLon;
  portENTER_CRITICAL(&sruMux);
  carValid = sruCarValid;
  carLat = sruCarLat1e6;
  carLon = sruCarLon1e6;
  stockValid = sruStockValid;
  stockLat = sruStockLat1e6;
  stockLon = sruStockLon1e6;
  portEXIT_CRITICAL(&sruMux);
  return (carValid && stockValid)
      ? sruDistanceMeters(carLat, carLon, stockLat, stockLon) : 0xFFFFFFFFu;
}

// hb / modified / foreign 计数快照
static void sruCountersSnapshot(uint32_t &hb, uint32_t &modified,
                                uint32_t &foreign) {
  portENTER_CRITICAL(&sruMux);
  hb = sruHbCount;
  modified = sruModifiedCount;
  foreign = sruForeign3db;
  portEXIT_CRITICAL(&sruMux);
}

// ── TX 屏障发送（单次持锁，不做 epoch 失配判定）─────────────────────
// 与 chinaRestoreEcho 同一条屏障（canTxBarrierMutex + p4CanSendFrame）。
// 本帧是召唤距离心跳，必须在 PARK/召唤期间发出，故与 0x331 回写一样
// 豁免 twaiNonSummonAdmissionOpen 非 R79 限流（p4CanSendFrame 本身也不查）。
static bool sruTxLocked(const uint8_t *payload8, uint8_t bus) {
  if (!canTxBarrierMutex) return false;
  if (xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(5)) != pdTRUE) return false;
  bool ok = false;
  if (!canTxAdministrativeHold && !canUsbPassive() && twaiReady &&
      bus < P4_CAN_COUNT && p4CanOnline[bus]) {
    CanFrame out{};
    out.bus = bus;
    out.can_id = SRU_PHONE_LOCATION_ID;
    out.can_dlc = 8;
    memcpy(out.data, payload8, 8);
    ok = (p4CanSendFrame(&out) == ESP_OK);
  }
  xSemaphoreGive(canTxBarrierMutex);
  return ok;
}

// 通用发送闸门：sruOn、!YL、车坐标新鲜、目标总线在线（+休眠/挂起/被动）。
// requireStockFresh：心跳还要「5 s 内收到过原厂 0x3DB」；反应式换写时
// 原厂帧刚到，由调用方直接持有模板，无需再查。
static bool sruSendGatesOk(uint32_t now, bool requireStockFresh) {
  if (!sruSupported() || !sruOn) return false;
  if (canTxAdministrativeHold || canUsbPassive() || !twaiReady) return false;
  if (recoverySleeping) return false;  // 休眠期绝不灌帧，避免阻止整车休眠
  const uint32_t carMs = sruCarMs;
  if (!sruCarValid || carMs == 0 ||
      (uint32_t)(now - carMs) > SRU_CAR_FRESH_MS) return false;
  if (requireStockFresh) {
    const uint32_t stockMs = sruStockMs;
    if (!sruStockValid || stockMs == 0 ||
        (uint32_t)(now - stockMs) > SRU_STOCK_FRESH_MS) return false;
  }
  return true;
}

// 坐标合理性：真实的手机/目标点坐标必须在全球范围内、非退化值，
// 且（车坐标已知时）落在车附近。BODY 假 0x3DB 解出的 ~1°/0° 坐标
// 距车约 3400 km，被这里拦下；车坐标未定之前一律不收模板。
static bool sruCoordsPlausible(int32_t lat, int32_t lon, int32_t carLat,
                               int32_t carLon, bool carKnown) {
  if (lat == 0 && lon == 0) return false;
  if (lat > SRU_COORD_MAX_LAT_1E6 || lat < -SRU_COORD_MAX_LAT_1E6) return false;
  if (lon > SRU_COORD_MAX_LON_1E6 || lon < -SRU_COORD_MAX_LON_1E6) return false;
  if (!carKnown) return false;
  return sruDistanceMeters(lat, lon, carLat, carLon) <= SRU_TEMPLATE_MAX_DIST_M;
}

// ── RX 观察（三个 CAN 接收循环都调用，与 lightingObserve 同位）────────
static void sruObserve(uint8_t bus, uint32_t id, uint8_t dlc,
                       const uint8_t *data, uint32_t ms) {
  if (!data || (id & 0x1fffffffUL) > 0x7ffUL) return;
  id &= 0x1fffffffUL;
  const uint32_t stamp = ms ? ms : 1u;

  if (id == SRU_LOCATION_STATUS_ID) {
    // 0x309 UI_locationStatus —— 车自己的 GPS
    if (dlc < 8) return;
    int32_t lat = 0, lon = 0;
    sruUnpackLatLon(data, &lat, &lon);
    portENTER_CRITICAL(&sruMux);
    sruCarLat1e6 = lat;
    sruCarLon1e6 = lon;
    sruCarMs = stamp;
    sruCarValid = true;
    portEXIT_CRITICAL(&sruMux);
    return;
  }

  if (id == SRU_GOAL_POINT_ID) {
    // 0x3DC 目标点 —— 只读解算 goalM，绝不改动。
    // 实测存在 lat=-91° 的「无目标点」哨兵帧（4073930A00000000），
    // 不能当有效坐标，否则 goalM 会虚报一万三千公里。
    if (dlc < 8) return;
    int32_t lat = 0, lon = 0;
    sruUnpackLatLon(data, &lat, &lon);
    const bool valid = (lat != 0 || lon != 0) &&
        lat <= SRU_COORD_MAX_LAT_1E6 && lat >= -SRU_COORD_MAX_LAT_1E6 &&
        lon <= SRU_COORD_MAX_LON_1E6 && lon >= -SRU_COORD_MAX_LON_1E6;
    portENTER_CRITICAL(&sruMux);
    if (valid) {
      sruGoalLat1e6 = lat;
      sruGoalLon1e6 = lon;
      sruGoalValid = true;
    } else {
      sruGoalValid = false;
    }
    portEXIT_CRITICAL(&sruMux);
    return;
  }

  if (id != SRU_PHONE_LOCATION_ID) return;
  // ── 0x3DB UI_phoneLocationStatus（原厂手机位置）──────────────────
  if (dlc < 8) return;
  int32_t lat = 0, lon = 0;
  sruUnpackLatLon(data, &lat, &lon);
  // 合理性过滤：必须能在车坐标已知时确认「这确实是手机位置」。
  // 同 ID 的 BODY 假帧在这里被拒，既不进模板也不换写。
  int32_t carLat = 0, carLon = 0;
  bool carKnown = false;
  portENTER_CRITICAL(&sruMux);
  carKnown = sruCarValid;
  carLat = sruCarLat1e6;
  carLon = sruCarLon1e6;
  portEXIT_CRITICAL(&sruMux);
  if (!sruCoordsPlausible(lat, lon, carLat, carLon, carKnown)) {
    sruForeign3db++;
    return;
  }
  uint8_t template8[8];
  portENTER_CRITICAL(&sruMux);
  sruStockLat1e6 = lat;
  sruStockLon1e6 = lon;
  sruStockMs = stamp;
  sruStockBus = bus;
  memcpy(sruStockData, data, 8);
  sruStockValid = true;
  memcpy(template8, sruStockData, 8);
  portEXIT_CRITICAL(&sruMux);

  // 反应式换写：立即回发坐标=车 GPS 的副本（modified 计数）。
  // 「5 s 内收到过原厂 0x3DB」在此刻天然成立，只需车坐标新鲜。
  const uint32_t now = (uint32_t)millis();
  if (!sruSendGatesOk(now, false)) { sruSkipGate++; return; }
  portENTER_CRITICAL(&sruMux);
  carLat = sruCarLat1e6;
  carLon = sruCarLon1e6;
  portEXIT_CRITICAL(&sruMux);
  sruPackLatLon(template8, carLat, carLon);
  if (sruTxLocked(template8, bus)) {
    portENTER_CRITICAL(&sruMux);
    if (sruModifiedCount != 0xFFFFFFFFu) sruModifiedCount++;
    portEXIT_CRITICAL(&sruMux);
  } else {
    sruTxFail++;
  }
}

// ── 10 Hz 心跳补发（hb 计数）────────────────────────────────────────
static void sruTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(SRU_HB_PERIOD_MS));
    const uint32_t now = (uint32_t)millis();
    if (!sruSendGatesOk(now, true)) { sruSkipGate++; continue; }
    uint8_t out8[8];
    int32_t carLat = 0, carLon = 0;
    portENTER_CRITICAL(&sruMux);
    memcpy(out8, sruStockData, 8);
    carLat = sruCarLat1e6;
    carLon = sruCarLon1e6;
    portEXIT_CRITICAL(&sruMux);
    sruPackLatLon(out8, carLat, carLon);
    const uint8_t bus = sruStockBus;
    if (sruTxLocked(out8, bus)) {
      portENTER_CRITICAL(&sruMux);
      if (sruHbCount != 0xFFFFFFFFu) sruHbCount++;
      sruLastHbMs = now ? now : 1u;
      portEXIT_CRITICAL(&sruMux);
    } else {
      sruTxFail++;
    }
  }
}

static TaskHandle_t sruTaskHandle = nullptr;

static bool sruStart() {
  if (sruTaskHandle) return true;
  return xTaskCreatePinnedToCore(sruTask, "sruHb", 4096, nullptr, 1,
                                 &sruTaskHandle, 0) == pdPASS;
}
