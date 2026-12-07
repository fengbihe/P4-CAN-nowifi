#pragma once
// ── 加热功能配置改写：后座加热 / 方向盘加热 ─────────────────────────
//
// GTW_carConfig (0x7FF) mux2 上的两个配置位：
//   GTW_rearSeatHeaters        bit 10|1   0=NONE / 1=KONGSBERG_LOW_POWER
//   GTW_steeringHeaterEnabled  bit 33|1   0=DISABLED / 1=ENABLED
//
// 实测（本车原始载荷 0253262C8C4DA690）：
//   frontSeatHeaters = 1 且 frontSeatHeatersEnabled = 1  → 前座能热
//   rearSeatHeaters  = 0                                 → 后座无按钮
//   steeringHeaterEnabled = 0，但 steeringHeaterType = 2  → 有硬件、功能关
// 同一条请求消息 0x273 UI_vehicleControl 里前/后座的 Req 位都在，
// 差别只在 carConfig 的配置位 —— 所以只翻配置位，不注入任何请求。
//
// 请求路径由车机自己发起，本模块绝不触碰：
//   后座  UI_rearLeft/Center/RightSeatHeatReq  (0x273)
//   方向盘 UI_steeringWheelHeatReq             (UI_vehicleControl2)
//
// 只改上述两位，其余位（含 GTW_rearSeatHeaterType / GTW_steeringHeaterType
// 等硬件类型位、精度位、校验位）原样保留。
//
// 发送走与 chinaRestoreEcho 同一套闸门与单次持锁：
//   管理员挂起 / USB 被动 / 目标总线在线 / 100ms 新鲜度 / canTxBarrierMutex。
// 0x7FF 在三条总线上是**内容一致**的网关镜像（实测 mux1/2 各只有 1 种载荷），
// 因此在哪条总线上收到就在哪条回发，保证读它的 ECU 能看到改写版。

#include <string.h>

// ── 编译期开关（见 user_config.h）──────────────────────────────────
#if CFG_REAR_SEAT_HEAT > 0
static const bool HEAT_REAR_SEAT_ON = true;
#else
static const bool HEAT_REAR_SEAT_ON = false;
#endif
#if CFG_STEER_HEAT > 0
static const bool HEAT_STEER_ON = true;
#else
static const bool HEAT_STEER_ON = false;
#endif

// ── 计数（DIAG 可读）──────────────────────────────────────────────
static volatile uint32_t heatTxOk = 0;       // 改写帧已发出
static volatile uint32_t heatTxFail = 0;     // 发送失败
static volatile uint32_t heatSkipGate = 0;   // 闸门拦下
static volatile uint32_t heatRearPatch = 0;  // 后座位 0→1 实际改动次数
static volatile uint32_t heatSteerPatch = 0; // 方向盘位 0→1 实际改动次数

// 后座加热位：0x7FF mux2 bit 10 = byte1 bit2
// 方向盘加热位：0x7FF mux2 bit 33 = byte4 bit1
static const uint8_t HEAT_REAR_BYTE = 1, HEAT_REAR_BIT = 2;
static const uint8_t HEAT_STEER_BYTE = 4, HEAT_STEER_BIT = 1;

// 收到原厂 0x7FF 时跟读一次。签名与 chinaRestoreEcho 对齐，便于并排挂钩。
static void heatObserve(uint8_t bus, uint32_t id, uint8_t dlc,
                        const uint8_t *data, uint32_t epoch, uint32_t ms) {
  if (!HEAT_REAR_SEAT_ON && !HEAT_STEER_ON) return;
  if (bus >= P4_CAN_COUNT || id != 0x7FFu || !data) return;
  if (dlc != 8u) return;
  if (data[0] != 0x02u) return;   // 只处理 mux2
  (void)epoch;

  const uint32_t now = (uint32_t)millis();
  if (canTxAdministrativeHold || canUsbPassive() || !twaiReady ||
      !p4CanOnline[bus] || (uint32_t)(now - ms) > 100u) {
    heatSkipGate++;
    return;
  }

  uint8_t out[8];
  memcpy(out, data, 8);
  const bool rearWasOff = HEAT_REAR_SEAT_ON && !(data[HEAT_REAR_BYTE] & (1u << HEAT_REAR_BIT));
  const bool steerWasOff = HEAT_STEER_ON && !(data[HEAT_STEER_BYTE] & (1u << HEAT_STEER_BIT));
  if (!rearWasOff && !steerWasOff) return;   // 已是目标值，不重复发
  if (rearWasOff) out[HEAT_REAR_BYTE] = (uint8_t)(out[HEAT_REAR_BYTE] | (1u << HEAT_REAR_BIT));
  if (steerWasOff) out[HEAT_STEER_BYTE] = (uint8_t)(out[HEAT_STEER_BYTE] | (1u << HEAT_STEER_BIT));

  if (!canTxBarrierMutex) { heatSkipGate++; return; }
  if (xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(5)) != pdTRUE) {
    heatSkipGate++;
    return;
  }
  bool ok = false;
  if (!canTxAdministrativeHold && !canUsbPassive() && twaiReady && p4CanOnline[bus]) {
    CanFrame out2{};
    out2.bus = bus;
    out2.can_id = 0x7FFu;
    out2.can_dlc = 8;
    memcpy(out2.data, out, 8);
    ok = (p4CanSendFrame(&out2) == ESP_OK);
  }
  xSemaphoreGive(canTxBarrierMutex);

  if (ok) {
    if (heatTxOk != 0xFFFFFFFFu) heatTxOk++;
    if (rearWasOff && heatRearPatch != 0xFFFFFFFFu) heatRearPatch++;
    if (steerWasOff && heatSteerPatch != 0xFFFFFFFFu) heatSteerPatch++;
  } else {
    if (heatTxFail != 0xFFFFFFFFu) heatTxFail++;
  }
}
