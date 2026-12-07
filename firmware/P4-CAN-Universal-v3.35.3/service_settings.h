#pragma once
static portMUX_TYPE serviceSettingsMux=portMUX_INITIALIZER_UNLOCKED;
static bool chinaRestoreEnabled=false;
static uint32_t chinaRestoreTxOk=0,chinaRestoreTxFail=0;
// 漏发计数（本项目新增）。实测：205 秒里仅 2 次漏发，两次都在约 12 秒后引发车机重启。
// 原因：原代码用 xSemaphoreTake(...,0) 抢不到 TX 屏障就静默放弃，而 R79 约 4.3 帧/s
// 在抢同一把锁。漏发那一拍车机只看到原厂 0x24，判为配置跳变 → 有序重启。
// 改为有界等待（0x331 在 CAN2 只有 1Hz，5ms 等待占空比 0.5%，可忽略）。
static volatile uint32_t chinaRestoreSkipBusy=0,chinaRestoreSkipGate=0;
// 闸门漏发的具体原因（1=管理员挂起 2=USB被动 3=CAN未全运行 4=epoch失配 5=帧过期）。
// 只报"闸门"不足以定位：那条 if 里有 5 个条件，修法各不相同。
static volatile uint8_t chinaRestoreGateWhy=0;
// 快照失败次数：canTxEpochSnapshot() 内部也是 take(0)，抢不到锁就返回 0，
// 于是 epoch!=0 判定失败 → 漏发。这是锁竞争，但发生在取 epoch 那一步，
// 不是本函数自己抢锁那一步（所以 SkipBusy 一直是 0，误导了排查方向）。
static volatile uint32_t chinaRestoreEpochZero=0;
// DLC 盲区：原代码 dlc!=6 直接静默 return，连计数都没有。若 P→D 切换时原厂
// 0x331 的 DLC 变化（已见过 CAN3 上是 DLC=8），我们会全部丢弃且完全看不见。
static volatile uint32_t chinaRestoreSeen=0,chinaRestoreBadDlc=0;
static volatile uint8_t chinaRestoreLastDlc=0;
static void serviceSettingsLoad(){Preferences p;if(p.begin("features",true)){chinaRestoreEnabled=p.getBool("chinaRestore",false);p.end();}}
static bool serviceSettingsSetRestore(bool enabled){
  if(!canTxBarrierMutex||xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(100))!=pdTRUE)return false;
  Preferences p;bool saved=false;
  if(p.begin("features",false)){saved=p.putBool("chinaRestore",enabled)==sizeof(bool);p.end();}
  if(saved){portENTER_CRITICAL(&serviceSettingsMux);chinaRestoreEnabled=enabled;portEXIT_CRITICAL(&serviceSettingsMux);}
  xSemaphoreGive(canTxBarrierMutex);return saved;
}
// One enqueue attempt per explicit click; no saved entry request or retry.
static esp_err_t serviceSettingsEnter(){
  const uint32_t epoch=canTxEpochSnapshot();
  if(!canTxBarrierMutex||xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(100))!=pdTRUE)return ESP_ERR_INVALID_STATE;
  esp_err_t err=ESP_ERR_INVALID_STATE;
  if(!canTxAdministrativeHold&&!canUsbPassive()&&p4CanAllRunning()&&epoch!=0u&&epoch==canTxBarrierState.epoch&&(p4CanBusB()!=P4_BODY||twaiNonSummonAdmissionOpen())){
    CanFrame out;out.bus=P4_BODY;out.can_id=0x339u;out.can_dlc=8;memset(out.data,0,sizeof(out.data));out.data[5]=0x80u;
    err=p4CanSendFrame(&out);
  }
  xSemaphoreGive(canTxBarrierMutex);return err;
}
// ModelY_CH: DAS_autopilot bits0..2, DAS_autopilotBase bits3..5.
static void chinaRestoreEcho(uint8_t bus,uint32_t id,uint8_t dlc,const uint8_t *data,uint32_t epoch,uint32_t ms){
  if(bus!=P4_CHASSIS||id!=0x331u||!data||!canTxBarrierMutex)return;
  chinaRestoreSeen++;
  if(dlc!=6u){chinaRestoreBadDlc++;chinaRestoreLastDlc=dlc;return;}
  portENTER_CRITICAL(&serviceSettingsMux);const bool enabled=chinaRestoreEnabled;portEXIT_CRITICAL(&serviceSettingsMux);
  if(!enabled)return;
  // 有界等待而非立即放弃：漏一拍就会引发车机重启，见上方注释。
  if(xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(5))!=pdTRUE){chinaRestoreSkipBusy++;return;}
  // ★ epoch==0 只说明"取快照时抢锁失败"，不是真的世代失配。此刻我们已持锁，
  //   直接读锁内权威值；非 0 且不等才是真失配，仍然拒绝（保留恢复安全检查）。
  //   帧新鲜度仍由下面的 <=100ms 判定把关。
  // ★ 单次持锁（采纳社区实测方法）：持锁后直接使用当前 epoch，不再比对 RX 时
  //   捕获的旧 epoch。新鲜度闸门 (<=100ms) 已保证载荷来自刚收到的真帧副本，
  //   控制器重建/恢复不改变该载荷的含义——原先的失配判定会在恢复插进
  //   「收→发」之间时白白丢掉这一拍，而漏一拍就是重启的起点。
  (void)epoch;
  const uint32_t useEpoch = canTxBarrierState.epoch;
  if (useEpoch == 0u) chinaRestoreEpochZero++;
  // ★ 目标总线在线即可发。原判据 p4CanAllRunning() 要求三条总线全在线且 CAN3
  //   收过帧（p4CanExtraFresh），冷启动/唤醒后 CAN3 未送第一帧前会把补发一起
  //   挡住，而 MCU 采样恰恰在这之前。
  const bool targetBusReady = twaiReady && p4CanOnline[bus];
  // ★ 本项目改动：这一帧豁免 PARK/召唤 的非 R79 限流（twaiNonSummonAdmissionOpen）。
  //   原策略在 P 档下队列 >14 帧就丢弃非 R79 注入，实测漏发 6 次、6 次都在约 12 秒后
  //   引发车机重启（标记持续秒数 = 连续漏发次数）。漏这一帧的代价是整车中控重启，
  //   远大于延后一个非关键注入；而它只有 1 帧/s（500kbit/s 下约 250µs，占空 0.025%），
  //   对 R79 的队列压力可忽略。其余注入仍受原限流保护，R79 优先级不变。
  if(!canTxAdministrativeHold&&!canUsbPassive()&&targetBusReady&&useEpoch!=0u&&(uint32_t)((uint32_t)millis()-ms)<=100u){
    CanFrame out;out.bus=bus;out.can_id=id;out.can_dlc=dlc;memcpy(out.data,data,dlc);out.data[0]=(out.data[0]&0xC0u)|0x1Bu;
    const esp_err_t err=p4CanSendFrame(&out);
    portENTER_CRITICAL(&serviceSettingsMux);if(err==ESP_OK)chinaRestoreTxOk++;else chinaRestoreTxFail++;portEXIT_CRITICAL(&serviceSettingsMux);
  } else {
    chinaRestoreSkipGate++;
    chinaRestoreGateWhy = canTxAdministrativeHold ? 1 : canUsbPassive() ? 2
        : !p4CanAllRunning() ? 3
        : (useEpoch==0u||useEpoch!=canTxBarrierState.epoch) ? 4 : 5;
  }
  xSemaphoreGive(canTxBarrierMutex);
}

#include "eap_anti_restart.h"  // EAP anti-restart: cached 0x331 replay for TLSSC Restore
