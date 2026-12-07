#pragma once
// ── SRU (sruOn) — 召唤距离解锁 · 纯函数层 ─────────────────────────────
// 把 UI_phoneLocationStatus (0x3DB, 车认为的手机位置) 的坐标段换成
// UI_locationStatus (0x309, 车自己的 GPS)，让车认为手机就在旁边，
// 从而消除召唤/泊车的 30 m 手机距离门槛。
//
// 坐标位布局（0x3DB / 0x309 / 0x3DC 三帧完全一样，预留帧亦同）：
//   lat  : bit  0 .. 27  (28 bit, 有符号, 1e-6 度, 小端位序)
//   lon  : bit 28 .. 56  (29 bit, 有符号, 1e-6 度, 小端位序)
//   其余 : bit 57 .. 63 = byte7 的位置精度字段 —— 只读不动
// 换写时只替换 lat|lon 这一段（bit 0..56），byte7 的精度位与 0x3DC 目标点
// 帧完全不碰。
//
// 本头文件不依赖 Arduino，可直接给 host 测试包含。

#include <stdint.h>
#include <math.h>

// UI_phoneLocationStatus —— 车认为的手机位置（被换写的目标帧）
static const uint32_t SRU_PHONE_LOCATION_ID = 0x3DBu;
// UI_locationStatus —— 车自己的 GPS（坐标来源）
static const uint32_t SRU_LOCATION_STATUS_ID = 0x309u;
// 目标点帧（只读用于 goalM，绝不改动）
static const uint32_t SRU_GOAL_POINT_ID = 0x3DCu;

// lat|lon 合计 57 bit（bit 0..56）；byte7 bit1..7 是精度字段，须保留。
static const uint64_t SRU_COORD_MASK = (1ULL << 57) - 1ULL;

static inline uint64_t sruRead64Le(const uint8_t *data) {
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | data[i];
  return v;
}

static inline void sruWrite64Le(uint8_t *data, uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    data[i] = (uint8_t)(v & 0xFFu);
    v >>= 8;
  }
}

// 解包 lat/lon（有符号 1e-6 度）。data 必须 8 字节。
static inline void sruUnpackLatLon(const uint8_t *data, int32_t *lat1e6,
                                   int32_t *lon1e6) {
  const uint64_t v = sruRead64Le(data);
  int32_t lat = (int32_t)(uint32_t)(v & 0xFFFFFFFULL);            // 28 bit
  if (lat & (1 << 27)) lat |= ~((1 << 27) - 1);                   // 符号扩展
  int32_t lon = (int32_t)(uint32_t)((v >> 28) & 0x1FFFFFFFULL);   // 29 bit
  if (lon & (1 << 28)) lon |= ~((1 << 28) - 1);                   // 符号扩展
  if (lat1e6) *lat1e6 = lat;
  if (lon1e6) *lon1e6 = lon;
}

// 把 lat/lon 写进 8 字节帧的 bit 0..56；bit 57..63（byte7 精度）原样保留。
static inline void sruPackLatLon(uint8_t *data, int32_t lat1e6, int32_t lon1e6) {
  uint64_t v = sruRead64Le(data);
  const uint64_t coord =
      ((uint64_t)((uint32_t)lat1e6 & 0xFFFFFFFULL)) |
      (((uint64_t)((uint32_t)lon1e6 & 0x1FFFFFFFULL)) << 28);
  v = (v & ~SRU_COORD_MASK) | (coord & SRU_COORD_MASK);
  sruWrite64Le(data, v);
}

// 球面近似距离（米）。1e-6 度整数坐标；近距离（召唤场景）误差可忽略。
// 两帧任一坐标无效时返回 0xFFFFFFFF。
static inline uint32_t sruDistanceMeters(int32_t latA1e6, int32_t lonA1e6,
                                         int32_t latB1e6, int32_t lonB1e6) {
  const double midLat = ((double)latA1e6 + (double)latB1e6) * 0.5e-6;
  const double dLat = ((double)latA1e6 - (double)latB1e6) * 1e-6;
  const double dLon = ((double)lonA1e6 - (double)lonB1e6) * 1e-6;
  const double x = dLon * 111320.0 * cos(midLat * 0.017453292519943295);
  const double y = dLat * 110574.0;
  return (uint32_t)(sqrt(x * x + y * y) + 0.5);
}
