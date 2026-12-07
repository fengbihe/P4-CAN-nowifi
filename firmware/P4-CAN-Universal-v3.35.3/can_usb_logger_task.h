#pragma once

// Protocol v2: physical bus numbers 1=BODY, 2=CHASSIS, 3=PARTY.
static size_t canUsbFormatControllers(char *line, size_t capacity, uint32_t session) {
  return (size_t)snprintf(line, capacity,
      "@CTRL,%lu,%lu,1,%lu,%lu,2,%lu,%lu,3,%lu,%lu\n",
      (unsigned long)session, (unsigned long)canUsbControllerEpoch,
      (unsigned long)p4CanMissed[0], (unsigned long)p4CanOverrun[0],
      (unsigned long)p4CanMissed[1], (unsigned long)p4CanOverrun[1],
      (unsigned long)p4CanMissed[2], (unsigned long)p4CanOverrun[2]);
}

static void canUsbTask(void *) {
  char command[64] = {}, line[256] = {}, initialControllers[160] = {};
  size_t commandLength = 0, length = 0, offset = 0;
  bool commandOverflow = false, stopping = false;
  uint64_t emitted = 0;
  uint32_t lastStatus = 0;
  uint8_t burst = 0;
  bool wasConnected = false, controllersDue = false, reportDue = false;
  // This task is the sole protocol writer; diagnostics builds must not mix it.
  for (;;) {
    if (!Serial) {
      // The hardware mode is deliberately retained on unplug, including PASSIVE.
      portENTER_CRITICAL(&canUsbMux);
      canUsbQueue.active = false;
      canUsbQueue.count = 0;
      __atomic_store_n(&canUsbCapturing, false, __ATOMIC_RELEASE);
      portEXIT_CRITICAL(&canUsbMux);
      length = offset = commandLength = 0;
      commandOverflow = stopping = controllersDue = reportDue = false;
      if (wasConnected) Serial.flush(); // HW CDC discards TX buffering when disconnected
      wasConnected = false;
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    if (!wasConnected) {
      wasConnected = true;
      length = (size_t)snprintf(line, sizeof(line), "\n@HELLO,2,%s\n", FW_VERSION);
    }
    // Send a complete line before accepting commands or selecting the next line.
    if (length) {
      const int space = Serial.availableForWrite();
      if (space > 0) {
        size_t chunk = length - offset;
        if (chunk > (size_t)space) chunk = (size_t)space;
        offset += Serial.write((const uint8_t *)line + offset, chunk);
        if (offset == length) { length = offset = 0; }
      }
      if (length || ++burst >= 32) {
        burst = 0;
        vTaskDelay(pdMS_TO_TICKS(1));
      }
      continue;
    }
    size_t budget = 64;
    while (budget-- && Serial.available()) {
      const char c = (char)Serial.read();
      if (c == '\r') continue;
      if (c != '\n') {
        if (commandLength + 1 < sizeof(command)) command[commandLength++] = c;
        else commandOverflow = true;
        continue;
      }
      command[commandLength] = 0;
      if (commandOverflow) {
        length = (size_t)snprintf(line, sizeof(line), "@ERROR,command_too_long\n");
      } else if (strcmp(command, "LOGGER HELLO") == 0) {
        length = (size_t)snprintf(line, sizeof(line), "@HELLO,2,%s\n", FW_VERSION);
      } else if (strcmp(command, "LOGGER START PASSIVE") == 0 ||
                 strcmp(command, "LOGGER START ACTIVE") == 0) {
        bool active; size_t pending;
        portENTER_CRITICAL(&canUsbMux);
        active = canUsbQueue.active; pending = canUsbQueue.count;
        portEXIT_CRITICAL(&canUsbMux);
        if (active || pending || stopping) {
          length = (size_t)snprintf(line, sizeof(line), "@ERROR,session_busy\n");
        } else {
          const bool passive = strcmp(command, "LOGGER START PASSIVE") == 0;
          if (!canUsbRequestMode(passive)) {
            length = (size_t)snprintf(line, sizeof(line), "@ERROR,mode_transition_failed\n");
          } else {
            // Baseline precedes capture admission, so early controller loss is
            // not hidden in a snapshot taken after frames have already queued.
            uint32_t nextSession = canUsbQueue.session + 1U;
            if (!nextSession) ++nextSession;
            canUsbFormatControllers(initialControllers, sizeof(initialControllers), nextSession);
            portENTER_CRITICAL(&canUsbMux);
            canUsbQueue.start(); emitted = 0;
            __atomic_store_n(&canUsbCapturing, true, __ATOMIC_RELEASE);
            const uint32_t session = canUsbQueue.session;
            portEXIT_CRITICAL(&canUsbMux);
            length = (size_t)snprintf(line, sizeof(line), "@START,%lu,%s\n",
                (unsigned long)session, passive ? "PASSIVE" : "ACTIVE");
            lastStatus = (uint32_t)millis();
            controllersDue = true;
          }
        }
      } else if (strcmp(command, "LOGGER STOP") == 0) {
        portENTER_CRITICAL(&canUsbMux);
        canUsbQueue.active = false;
        __atomic_store_n(&canUsbCapturing, false, __ATOMIC_RELEASE);
        portEXIT_CRITICAL(&canUsbMux);
        stopping = true;
      } else if (strcmp(command, "LOGGER STATUS") == 0) {
        lastStatus = (uint32_t)millis() - 1000U;
      } else if (strncmp(command, "LOGGER SET ", 11) == 0) {
        // 运行期调参（本项目新增）：仅内存生效，重启后回到 user_config.h 的编译期值。
        // 全部走上游已有的 setter，保留其原有闸门校验。
        char name[16] = {};
        int value = -1;
        const char *arg = command + 11;
        const char *sp = strchr(arg, ' ');
        bool ok = false;
        if (sp && (size_t)(sp - arg) < sizeof(name)) {
          memcpy(name, arg, (size_t)(sp - arg));
          const char *vs = sp + 1;
          if (*vs >= '0' && *vs <= '9' && *(vs + 1) == 0) value = *vs - '0';
        }
        if (value >= 0) {
          if (!strcmp(name, "summon")) {
            ok = (value <= 3) && summonHeartbeatOverrideApply(true, (uint8_t)value);
            // 值 0..3 都是合法心跳值；开关单独用 summonOn
          } else if (!strcmp(name, "summonOn")) {
            ok = summonHeartbeatOverrideApply(value != 0, summonHeartbeatOverrideValue);
          } else if (!strcmp(name, "sruOn")) {
            // 与本段其它项不同：写 NVS sruOn，断电保持（用户无网页开关可用）。
            ok = sruApply(value != 0);
          } else if (!strcmp(name, "shift")) {
            gearShiftConfig.enabled = (value != 0); ok = true;
          } else if (!strcmp(name, "restore")) {
            portENTER_CRITICAL(&serviceSettingsMux);
            chinaRestoreEnabled = (value != 0);
            portEXIT_CRITICAL(&serviceSettingsMux); ok = true;
          } else if (!strcmp(name, "tlssc")) {
            tlsscEnabled = (value != 0); ok = true;
          } else if (!strcmp(name, "alc")) {
            portENTER_CRITICAL(&autoLc293Mux);
            uiAutoLaneChangeEnabled = (value != 0);
            portEXIT_CRITICAL(&autoLc293Mux); ok = true;
          } else if (!strcmp(name, "blink")) {
            ok = setAutoBlinkerEnabled(value != 0, false);
          }
        }
        length = (size_t)snprintf(line, sizeof(line), "@SET,%s,%d,%u\n",
            name[0] ? name : "?", value, (unsigned)(ok ? 1 : 0));
      } else if (strcmp(command, "LOGGER DIAG") == 0) {
        // 附加诊断：召唤覆盖状态/计数 + 三路发送计数。纯新增命令，不影响原协议。
        bool shEn; uint8_t shVal; uint32_t shApplied, shBlocked, shFail;
        portENTER_CRITICAL(&lab3f8Mux);
        shEn = summonHeartbeatOverrideEnabled; shVal = summonHeartbeatOverrideValue;
        shApplied = summonHeartbeatAppliedCount; shBlocked = summonHeartbeatBlocked;
        shFail = summonHeartbeatTxFail;
        portEXIT_CRITICAL(&lab3f8Mux);
        uint32_t sruHb, sruMod, sruForeign;
        sruCountersSnapshot(sruHb, sruMod, sruForeign);
        length = (size_t)snprintf(line, sizeof(line),
            "@DIAG,summon,%u,%u,%lu,%lu,%lu,tx,%lu,%lu,%lu,%lu,%lu,%lu,restore,%u,%lu,%lu,stock,%u,%u,eap,%u,%lu,%lu,%lu,%u,shift,%u,%u,%u,ui,%u,%lu,%lu,%u,r79,%u,%u,%u,%lu,%lu,%lu,crskip,%lu,%lu,shed,%lu,%lu,gwhy,%u,rec,%lu,%lu,%lu,%lu,%lu,ep0,%lu,seen,%lu,%lu,%u,gap331,%lu,preboot,%lu,fault,%lu,%lu,%lu,cold,%lu,%lu,%lu,sru,%u,%u,%lu,%lu,%lu,%lu,%lu,heat,%u,%u,%lu,%lu,%lu,%lu,%lu\n",
            (unsigned)shEn, (unsigned)shVal, (unsigned long)shApplied,
            (unsigned long)shBlocked, (unsigned long)shFail,
            (unsigned long)p4CanTxAccepted[0], (unsigned long)p4CanTxRejected[0],
            (unsigned long)p4CanTxAccepted[1], (unsigned long)p4CanTxRejected[1],
            (unsigned long)p4CanTxAccepted[2], (unsigned long)p4CanTxRejected[2],
            (unsigned)chinaRestoreEnabled, (unsigned long)chinaRestoreTxOk,
            (unsigned long)chinaRestoreTxFail,
            (unsigned)((lab3f8CanBData[0] >> 2) & 0x03u),
            (unsigned)(lab3f8CanBValid && lab3f8CanBDlc == 8u),
            (unsigned)eapNrFrameValid, (unsigned long)eapNrReplayOk,
            (unsigned long)eapNrReplayFail, (unsigned long)eapNrReplayBusy,
            (unsigned)eapNrBurst,
            (unsigned)gearShiftConfig.enabled,
            (unsigned)gearShiftLastDeny,
            (unsigned)gearShiftConfig.requireSeatbelt,
            (unsigned)((int32_t)(eapForceUntil - (uint32_t)millis()) > 0),
            (unsigned long)(uiDriverAssistLastRxMs ? ((uint32_t)millis() - uiDriverAssistLastRxMs) : 0xFFFFFFFFUL),
            (unsigned long)(eapNrStockMs ? ((uint32_t)millis() - eapNrStockMs) : 0xFFFFFFFFUL),
            (unsigned)eapNrSkipWhy,
            (unsigned)r79Hw3Enabled,
            (unsigned)activeProfileR79Hw3Supported(),
            (unsigned)r79Bit18Policy,
            (unsigned long)r79LabTxOk, (unsigned long)r79LabTxFail,
            (unsigned long)(r79LabLastTxMs ? ((uint32_t)millis() - r79LabLastTxMs) : 0xFFFFFFFFUL),
            (unsigned long)chinaRestoreSkipBusy, (unsigned long)chinaRestoreSkipGate,
            (unsigned long)twaiNonSummonShed, (unsigned long)twaiParkSoftShed,
            (unsigned)chinaRestoreGateWhy,
            (unsigned long)canTxBarrierState.epoch,
            (unsigned long)canTwaiBusOffCount, (unsigned long)canTwaiStoppedCount,
            (unsigned long)canTwaiLocalRecoveryStartCount,
            (unsigned long)canTwaiRestartOkCount,
            (unsigned long)chinaRestoreEpochZero,
            (unsigned long)chinaRestoreSeen, (unsigned long)chinaRestoreBadDlc,
            (unsigned)chinaRestoreLastDlc,
            (unsigned long)eapNrStockGapRearms,
            (unsigned long)eapNrPreBootRearms,
            (unsigned long)eapFaultMarkCount, (unsigned long)eapForceSuppressed,
            (unsigned long)(eapFaultMarkMs ? ((uint32_t)millis() - eapFaultMarkMs) : 0xFFFFFFFFUL),
            (unsigned long)eapNrColdBootOk, (unsigned long)eapNrSleepSkips,
            (unsigned long)eapNrBootUiMs,
            (unsigned)(sruOn ? 1 : 0), (unsigned)sruStateCode(),
            (unsigned long)sruGoalMeters(), (unsigned long)sruStockMeters(),
            (unsigned long)sruHb, (unsigned long)sruMod, (unsigned long)sruForeign,
            (unsigned)(HEAT_REAR_SEAT_ON ? 1 : 0), (unsigned)(HEAT_STEER_ON ? 1 : 0),
            (unsigned long)heatTxOk, (unsigned long)heatTxFail,
            (unsigned long)heatSkipGate, (unsigned long)heatRearPatch,
            (unsigned long)heatSteerPatch);
      } else {
        length = (size_t)snprintf(line, sizeof(line), "@ERROR,unknown_command\n");
      }
      commandLength = 0; commandOverflow = false;
      if (length) break;
    }
    if (length) continue;
    const uint32_t now = (uint32_t)millis();
    uint32_t session; uint64_t seen, queued, dropped; size_t pending;
    bool active;
    portENTER_CRITICAL(&canUsbMux);
    session = canUsbQueue.session; seen = canUsbQueue.seen;
    queued = canUsbQueue.queued; dropped = canUsbQueue.dropped;
    pending = canUsbQueue.count; active = canUsbQueue.active;
    portEXIT_CRITICAL(&canUsbMux);
    if (controllersDue || (!reportDue && ((active && (uint32_t)(now - lastStatus) >= 1000U) || (stopping && !pending)))) {
      if (controllersDue) {
        length = strlen(initialControllers);
        memcpy(line, initialControllers, length + 1U);
      } else length = canUsbFormatControllers(line, sizeof(line), session);
      reportDue = !controllersDue;
      controllersDue = false;
      continue;
    }
    if (reportDue) {
      const bool finalStop = stopping && !pending;
      length = (size_t)snprintf(line, sizeof(line), "@%s,%lu,%llu,%llu,%llu,%llu\n",
          finalStop ? "STOP" : "STAT", (unsigned long)session,
          (unsigned long long)seen, (unsigned long long)queued,
          (unsigned long long)dropped, (unsigned long long)(queued - emitted));
      if (finalStop) stopping = false;
      reportDue = false; lastStatus = now;
      continue;
    }
    CanUsbFrame frame = {};
    portENTER_CRITICAL(&canUsbMux);
    const bool popped = canUsbQueue.pop(frame);
    portEXIT_CRITICAL(&canUsbMux);
    if (popped) {
      length = canUsbFormatFrame(line, sizeof(line), frame);
      if (length) ++emitted; // next selection happens only after the line is sent
    } else vTaskDelay(pdMS_TO_TICKS(2));
  }
}
