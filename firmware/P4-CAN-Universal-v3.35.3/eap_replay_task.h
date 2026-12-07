#pragma once
// ============================================================================
//  EAP 防重启回放 —— 独立任务版（本项目新增，非上游代码）
// ============================================================================
//  结构参照 baicyber/P4can-No-Reboot 的 feifan_eap_norestart.h：
//    「先判全部闸门，最后才一次性发送」，而不是上游 PR #15 的
//    「先抢 TX 屏障，再判闸门」。
//
//  为什么这个顺序重要（实测）：
//    上游版把 xSemaphoreTake(canTxBarrierMutex, 0) 放在最前面，而它挂在
//    CAN B 任务的服务循环里 —— 那个循环自身频繁持锁（R79 立即/重试/周期、
//    TSL9、连续 AP、灯光）。结果每周期都抢锁失败，连「该不该发」都判不到。
//    四份行车日志：让位计数上万，本轮帧数恒为 0。
//
//    改成闸门优先后，绝大多数周期在「车自己在发帧」这一条就 return 了，
//    根本不碰锁 —— 锁竞争少一个数量级，也不占用本该给 R79 的屏障。
//
//  发送改用 can_core.h 的 canTxTwaiTransmit()：
//    它内部一次性完成「抢锁 → 判 epoch → 发送 → 放锁」，
//    与本固件其它注入路径（踏板映射、AP 档位）用的是同一个入口。
//    锁忙返回 ESP_ERR_TIMEOUT，只计 busy、不推进节流时间戳，下周期自然重试。
//
//  本项目额外增加：MCU 重启窗口检测（见下），上游与 baicyber 版都没有。
//  上游 eap_anti_restart.h 保持逐字节未修改，缓存与计数器复用它的变量。
// ============================================================================
#include <Arduino.h>

static TaskHandle_t eapReplayTaskHandle = nullptr;

// ── MCU 重启检测（本项目新增）────────────────────────────────
// 实测指纹（两次独立采集）：MCU 重启时 UI_* 帧停 9.2 / 19.5 秒，
// 而同期 DAS_*（0x331/0x399）与车身帧一帧不停。
// 所以「总线静默」检测不到 MCU 重启，必须看 UI_* 自己的空档。
//
// 为什么这个窗口必须跳过让位规则：
//   MCU 重启期间 AP 仍以 4Hz 广播「原版」0x331（实测 718 个间隔无一超 2 秒）。
//   让位规则因此恒成立 —— 但车发的是未修改的原版，MCU 起来采样先读到
//   原版就锁存禁用态。这正是最需要主动抢发的时刻。
static constexpr uint32_t EAP_UI_STALE_MS = 3000;
static constexpr uint32_t EAP_FORCE_MS    = 25000;
static uint32_t eapLastUiMs   = 0;
static uint32_t eapForceUntil = 0;

// 上一次「没发出去」的原因。之前六份日志都只能看到「本轮帧数 0」，
// 却分不清是哪一条闸门挡的 —— 让位规则和抢锁失败长得一模一样。
// 这个码把每条 return 路径区分开，DIAG 直接读它。
enum : uint8_t {
  EAP_WHY_SENT = 0, EAP_WHY_RESTORE_OFF, EAP_WHY_NOT_CHASSIS,
  EAP_WHY_TX_GATE, EAP_WHY_NOT_RUNNING, EAP_WHY_WINDOW,
  EAP_WHY_BURST_CAP, EAP_WHY_NO_CACHE, EAP_WHY_STOCK_FRESH,
  EAP_WHY_THROTTLE, EAP_WHY_TX_BUSY, EAP_WHY_SEND_FAIL, EAP_WHY_LIFETIME_CAP,
  EAP_WHY_BUS_QUIET, EAP_WHY_SLEEPING
};
static volatile uint8_t eapNrSkipWhy = EAP_WHY_SENT;

// 强制窗口每 25 秒会自我续期（UI 一直不回来就一直续），单靠 burst 配额
// 拦不住长时间停机。这里给单次上电一个硬上限：3000 帧 ≈ 10 Hz 跑 5 分钟，
// 相对实测最长的 19.5 秒重启有极大余量，同时守住「绝不无限期造帧」。
static constexpr uint16_t EAP_NR_LIFETIME_MAX = 3000u;
static volatile uint16_t eapNrTotal = 0;

// 追加触发：原厂 0x331 静默超阈值后恢复 → 视为新一轮上电，重开窗口。
// 语义取自 CARyanChan/P4can-universal-noreboot 的 tlssc_norestart.h
// （他反汇编闭源 rebootfix 得到的阈值是 14999，这里用 15000）。
// 注意：本车实测 MCU 重启时 0x331 一帧不停（它是 AP 发的），所以这条
// 预期很少命中；加它是为了覆盖 AP 自身重启 / 别的车型软件版本，
// 并用计数器证实它到底有没有命中，而不是靠推断。
// 与现有的 UI 停更检测并存，不替换。
static constexpr uint32_t EAP_STOCK_GAP_MS = 15000u;
static uint32_t eapPrevStockMs = 0;
static volatile uint32_t eapNrStockGapRearms = 0;

// ★ 总线存活判据（必须有）：没有帧就没有节点 ACK，主动补发会让控制器
//   无限重传 → 错误计数累加 → bus-off → 恢复 → epoch 推进 → 更多漏发。
//   实测：深度休眠时 CAN2 静默 227.9 秒，而旧版强制窗口每 25 秒自我续期，
//   整段休眠都在以 10Hz 往死总线灌帧 —— 这是在制造它要解决的问题。
//   现在要求 CAN B 近期有帧才允许补发；总线一活过来立刻恢复。
static constexpr uint32_t EAP_BUS_ALIVE_MS = 2000u;

// ★ 冷启动抢发（本项目新增）：本次上电还没见过任何 UI 帧时，不被 2 秒让位规则
//   掐断，保持 10Hz 直到 MCU 启动完成（第一帧 UI_*），覆盖 MCU 的启动采样瞬间。
//   用独立 latch 而非直接判 ui==0：uiDriverAssistLastRxMs 在每次 CAN B 恢复时
//   会被清零（can_runtime.h 的 invalidate），若直接用它，休眠期每 10 秒一次的
//   全重启会反复误触发抢发、往半睡总线灌帧。latch 仅上电初始化为 false，恢复不清。
//   见过第一帧 UI 后 latch 置 true 并保持到掉电，让位规则恢复原行为。
static bool eapNrBootUiSeen = false;

// 冷启动/休眠的可观测计数（DIAG 上电以来累计，事后再连也能读到）：
//   coldBootOk = 冷启动抢发阶段真正发出去的帧数（>0 即证明该阶段工作过）
//   sleepSkips = 休眠闸门拦下的次数（>0 即证明休眠期没有灌帧）
//   bootUiMs   = 本次上电第一帧 UI 的时刻（0 = 还没见过；用于算冷启动阶段时长）
static volatile uint32_t eapNrColdBootOk = 0;
static volatile uint32_t eapNrSleepSkips = 0;
static volatile uint32_t eapNrBootUiMs = 0;

// ★ 早开窗触发：总线活着但 0x331 已停 >3 秒 = AP 还没起来、车机可能正在启动。
//   这比「UI 停更 3 秒」更早（UI 停更是事后响应，可能已晚于锁存时刻）。
//   只重开窗口、不开强制窗口 —— 0x331 已 stale >2s，让位规则自然不挡；
//   AP 一恢复发帧，让位规则立刻接管停手，安全边界不变。
static constexpr uint32_t EAP_STOCK_STALE_MS = 3000u;
static volatile uint32_t eapNrPreBootRearms = 0;
static uint32_t eapLastPreBootMs = 0;

// ★ 故障标志识别：UI 停更 ≠ 车机重启。
//   实测（20261129-163053）：0x3F8 停发 70 秒，但全程无故障标志、无漏发，
//   0x331 一直在发 —— 那是中控屏息屏，不是重启。而旧判据把它当重启，
//   开强制窗口白灌了 986 帧（≈98 秒 10Hz），一次息屏烧掉 3000 上限的三分之一。
//   真重启的指纹（7 次事件全部命中）：
//     · CAN2 0x346  byte0 的 bit4~6 状态字段 3 → 4
//     · CAN2 0x3F8  byte1.bit5 与 byte6.bit0 同时清零
//   现在要求「UI 停更」且「近期见过故障标志」才开强制窗口。
//   45 秒窗口 = 标志→10秒倒计时→3秒停更判定→25秒强制窗口续期，留余量。
static constexpr uint32_t EAP_FAULT_RECENT_MS = 45000u;
static volatile uint32_t eapFaultMarkMs = 0;
static volatile uint32_t eapFaultMarkCount = 0;
static volatile uint32_t eapForceSuppressed = 0;
static uint8_t eapLast346State = 0xFFu;

static void eapNrObserveFaultMarker(uint8_t bus, uint32_t id, uint8_t dlc,
                                    const uint8_t *data, uint32_t ms) {
  if (bus != P4_CHASSIS || !data) return;
  bool hit = false;
  if (id == 0x3F8u) {
    if (dlc >= 8 && !(data[1] & 0x20u) && !(data[6] & 0x01u)) hit = true;
  } else if (id == 0x346u) {
    if (dlc < 1) return;
    const uint8_t st = (uint8_t)((data[0] >> 4) & 7u);
    if (st == 4u && eapLast346State != 4u) hit = true;
    eapLast346State = st;
  } else {
    return;
  }
  if (hit) {
    eapFaultMarkMs = ms ? ms : 1u;
    if (eapFaultMarkCount != 0xFFFFFFFFu) eapFaultMarkCount++;
  }
}

static void eapReplayTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(EAP_NR_PERIOD_MS));   // 10 Hz

    // ── 1. 全部闸门先判，此处绝不触碰 TX 屏障 ──────────────
    portENTER_CRITICAL(&serviceSettingsMux);
    const bool enabled = chinaRestoreEnabled;
    portEXIT_CRITICAL(&serviceSettingsMux);
    if (!enabled) { eapNrSkipWhy = EAP_WHY_RESTORE_OFF; continue; }
    if (!activeCanBIsChassis()) { eapNrSkipWhy = EAP_WHY_NOT_CHASSIS; continue; }
    if (!twaiReady || canTxAdministrativeHold || canUsbPassive()) {
      eapNrSkipWhy = EAP_WHY_TX_GATE; continue;
    }
    // 目标总线（CAN B / CHASSIS）在线即可补发。原 p4CanAllRunning() 要求三条
    // 总线全在线且 CAN3 收过帧，冷启动后 CAN3 未起前会把补发一起挡住。
    if (!twaiReady || !p4CanOnline[p4CanBusB()]) {
      eapNrSkipWhy = EAP_WHY_NOT_RUNNING; continue;
    }

    const uint32_t now = (uint32_t)millis();

    // ── 总线存活：没帧就没人 ACK，绝不补发 ──────────────────
    const uint32_t lastB = lastCanBFrameMs;
    const bool busAlive = (lastB != 0) && (uint32_t)(now - lastB) <= EAP_BUS_ALIVE_MS;
    if (!busAlive) { eapNrSkipWhy = EAP_WHY_BUS_QUIET; continue; }

    // ── 休眠闸门：supervisor 判定整车休眠时无条件停发 ─────────
    //   兜底冷启动抢发与强制窗口：休眠（含"休眠但不断电"）期间绝不灌帧，
    //   避免持续 CAN 活动把车拽醒、阻止完成休眠。
    if (recoverySleeping) {
      if (eapNrSleepSkips != 0xFFFFFFFFu) eapNrSleepSkips++;
      eapNrSkipWhy = EAP_WHY_SLEEPING; continue;
    }

    // ── 早开窗：总线活着但 0x331 停 >3 秒（AP 未起、车机可能在启动）──
    if (eapNrStockMs != 0 && (uint32_t)(now - eapNrStockMs) > EAP_STOCK_STALE_MS &&
        (uint32_t)(now - eapLastPreBootMs) > EAP_NR_WINDOW_MS) {
      eapLastPreBootMs = now ? now : 1u;
      eapNrArmedMs = 0;
      eapNrBurst   = 0;
      if (eapNrPreBootRearms != 0xFFFFFFFFu) eapNrPreBootRearms++;
    }

    // 追加触发：原厂 0x331 相邻两帧间隔超 15 秒 → 重开窗口（不开发强制窗口，
    // 仍受 2 秒让位规则约束，避免车连续发时我们抢总线）。
    const uint32_t stock = eapNrStockMs;
    if (stock != 0 && eapPrevStockMs != 0 && stock != eapPrevStockMs &&
        (uint32_t)(stock - eapPrevStockMs) > EAP_STOCK_GAP_MS) {
      eapNrArmedMs = 0;
      eapNrBurst   = 0;
      if (eapNrStockGapRearms != 0xFFFFFFFFu) eapNrStockGapRearms++;
    }
    if (stock != 0) eapPrevStockMs = stock;

    // MCU 重启窗口：UI_* 停更超阈值 → 开强制窗口并重置配额
    const uint32_t ui = uiDriverAssistLastRxMs;
    if (ui != 0 && !eapNrBootUiSeen) {
      eapNrBootUiSeen = true;   // 本次上电已见过 UI = MCU 启动完成
      eapNrBootUiMs = now ? now : 1u;
    }
    const bool uiStale = (ui != 0 && ui == eapLastUiMs &&
                          (uint32_t)(now - ui) > EAP_UI_STALE_MS);
    const bool recentFault = (eapFaultMarkMs != 0 &&
                              (uint32_t)(now - eapFaultMarkMs) <= EAP_FAULT_RECENT_MS);
    if (uiStale && (int32_t)(now - eapForceUntil) >= 0) {
      if (recentFault) {
        eapForceUntil = now + EAP_FORCE_MS;
        eapNrArmedMs = 0;
        eapNrBurst   = 0;
      } else {
        // UI 停更但没有故障标志 → 大概率只是息屏，不开强制窗口、不灌帧
        if (eapForceSuppressed != 0xFFFFFFFFu) eapForceSuppressed++;
      }
    }
    if (ui != 0) eapLastUiMs = ui;
    const bool forceWindow = (int32_t)(eapForceUntil - now) > 0;

    if (eapNrArmedMs == 0) eapNrArmedMs = now ? now : 1u;
    if ((uint32_t)(now - eapNrArmedMs) > EAP_NR_WINDOW_MS) {
      eapNrSkipWhy = EAP_WHY_WINDOW; continue;
    }
    if (eapNrBurst >= EAP_NR_MAX_FRAME) { eapNrSkipWhy = EAP_WHY_BURST_CAP; continue; }
    if (eapNrTotal >= EAP_NR_LIFETIME_MAX) { eapNrSkipWhy = EAP_WHY_LIFETIME_CAP; continue; }
    if (!eapNrFrameValid) {
      eapNrReplaySkip++; eapNrSkipWhy = EAP_WHY_NO_CACHE; continue;
    }
    // 冷启动阶段（本次上电未见 UI）不让位：AP 约 1 秒就开口，若照旧 2 秒让位，
    // 回放会在 MCU 几十秒后启动采样之前就停掉，覆盖不到真正危险的那一刻。
    const bool coldBoot = !eapNrBootUiSeen;
    if (!forceWindow && !coldBoot && eapNrStockMs &&
        (uint32_t)(now - eapNrStockMs) < EAP_NR_STOCK_FRESH_MS) {
      eapNrSkipWhy = EAP_WHY_STOCK_FRESH; continue;
    }
    if (eapNrLastReplayMs &&
        (uint32_t)(now - eapNrLastReplayMs) < EAP_NR_PERIOD_MS) {
      eapNrSkipWhy = EAP_WHY_THROTTLE; continue;
    }

    // ── 2. 构造帧（仍不碰锁）──────────────────────────────
    twai_message_t out = {};
    out.identifier = 0x331u;
    out.extd = 0;
    out.rtr = 0;
    out.data_length_code = eapNrFrameLen;
    for (uint8_t i = 0; i < eapNrFrameLen && i < 8; i++) out.data[i] = eapNrFrame[i];

    // ── 3. 单次持锁发送：不做 epoch 失配判定、不要求全总线新鲜 ────
    //   采纳社区实测方法，避免恢复/重装插在「准备→发送」之间造成丢帧。
    const esp_err_t err = canTxTwaiTransmitRelaxed(&out);
    eapNrLastErr = (int16_t)err;
    if (err == ESP_ERR_TIMEOUT) {
      // 锁被别的注入短暂占用：只计 busy，不推进节流、不计 burst，下周期重试
      eapNrReplayBusy++;
      eapNrSkipWhy = EAP_WHY_TX_BUSY;
      continue;
    }
    eapNrLastReplayMs = now ? now : 1u;
    eapNrBurst++;
    eapNrTotal++;
    if (err == ESP_OK) {
      eapNrReplayOk++;
      if (coldBoot && eapNrColdBootOk != 0xFFFFFFFFu) eapNrColdBootOk++;
      eapNrSkipWhy = EAP_WHY_SENT;
    }
    else { eapNrReplayFail++; eapNrSkipWhy = EAP_WHY_SEND_FAIL; }
  }
}

static bool eapReplayStart() {
  if (eapReplayTaskHandle) return true;
  return xTaskCreatePinnedToCore(eapReplayTask, "eapRp", 4096, nullptr, 1,
                                 &eapReplayTaskHandle, 0) == pdPASS;
}
