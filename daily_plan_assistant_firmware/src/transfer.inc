// -----------------------------------------------------------------------------
// Files over the serial port, used by tools/device.py. Replies start with "@".
// A file is received into a temporary file, checked (size, CRC32, read back,
// content) and only then replaces the old one.
// -----------------------------------------------------------------------------
constexpr char UPLOAD_PATH[] = "/upload.tmp";
constexpr size_t MUSIC_MAX_BYTES = 6UL * 1024UL * 1024UL;
constexpr size_t UPLOAD_CHUNK = 4096; // Sent only after the last one is stored.

void uploadError(const char *why) {
  LittleFS.remove(UPLOAD_PATH);
  Serial.printf("\n@ERR %s\n", why);
}

bool receiveUpload(size_t size, uint32_t crc, const char *title) {
  static uint8_t buffer[UPLOAD_CHUNK];
  if (LittleFS.totalBytes() - LittleFS.usedBytes() < size + 64 * 1024) {
    uploadError("not enough free space");
    return false;
  }
  File file = LittleFS.open(UPLOAD_PATH, "w");
  if (!file) { uploadError("cannot create a file"); return false; }
  while (Serial.available() > 0) Serial.read();
  Serial.printf("\n@READY %u\n", static_cast<unsigned>(UPLOAD_CHUNK));

  size_t done = 0;
  uint32_t seen = 0, shownMs = 0;
  const char *failure = nullptr;
  while (done < size && !failure) {
    const size_t want = std::min(UPLOAD_CHUNK, size - done);
    size_t have = 0;
    uint32_t lastMs = millis();
    while (have < want) {
      feedWatchdog();
      const int waiting = Serial.available();
      if (waiting > 0) {
        have += Serial.read(buffer + have, std::min<size_t>(waiting, want - have));
        lastMs = millis();
      } else if (millis() - lastMs > 5000) {
        failure = "timed out; data was lost or the sender stopped";
        break;
      } else delay(1);
    }
    if (failure) break;
    if (file.write(buffer, want) != want) { failure = "writing to flash failed"; break; }
    seen = esp_rom_crc32_le(seen, buffer, want);
    done += want;
    if (millis() - shownMs > 500) {
      shownMs = millis();
      writeLcd(title, String(static_cast<unsigned>(done * 100 / size)) + "%");
    }
    Serial.printf("@ACK %u\n", static_cast<unsigned>(done));
  }
  file.close();
  if (!failure && seen != crc) failure = "checksum differs: damaged on the way";
  if (!failure) { // Read it back from flash.
    File check = LittleFS.open(UPLOAD_PATH, "r");
    uint32_t stored = 0;
    size_t total = 0;
    while (check && total < size) {
      const size_t n = check.read(buffer, UPLOAD_CHUNK);
      if (n == 0) break;
      stored = esp_rom_crc32_le(stored, buffer, n);
      total += n;
      feedWatchdog();
    }
    if (check) check.close();
    if (total != size || stored != crc) failure = "checksum differs after writing to flash";
  }
  if (failure) {
    uploadError(failure);
    return false;
  }
  return true;
}

// Length of the MPEG layer III frame with this header, or 0 if it is not one.
size_t mp3FrameBytes(const uint8_t *h) {
  if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || (h[1] & 0x06) != 0x02) return 0;
  const int version = (h[1] >> 3) & 3, bitrate = h[2] >> 4, rate = (h[2] >> 2) & 3;
  if (version == 1 || bitrate == 0 || bitrate == 15 || rate == 3) return 0;
  static const uint16_t v1[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
  static const uint16_t v2[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
  static const uint16_t hz[] = {44100, 48000, 32000};
  const uint32_t sampleRate = hz[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
  const uint32_t kbps = version == 3 ? v1[bitrate] : v2[bitrate];
  return (version == 3 ? 144000UL : 72000UL) * kbps / sampleRate + ((h[2] >> 1) & 1);
}

// An optional ID3 tag, then several frames that follow each other exactly.
bool looksLikeMp3(const char *path) {
  File file = LittleFS.open(path, "r");
  if (!file) return false;
  uint8_t h[10];
  size_t at = 0;
  if (file.read(h, 10) == 10 && !memcmp(h, "ID3", 3)) {
    at = 10 + ((h[6] & 127UL) << 21 | (h[7] & 127UL) << 14 | (h[8] & 127UL) << 7 | (h[9] & 127UL));
    if (h[5] & 0x10) at += 10;
  }
  int frames = 0;
  while (frames < 8 && file.seek(at) && file.read(h, 4) == 4) {
    const size_t length = mp3FrameBytes(h);
    if (!length) break;
    at += length;
    ++frames;
  }
  file.close();
  return frames == 8;
}

void sendBytes(const uint8_t *data, size_t length) {
  uint32_t lastMs = millis();
  while (length > 0 && millis() - lastMs < 3000) {
    const size_t n = Serial.write(data, std::min<size_t>(length, 256));
    if (n) { data += n; length -= n; lastMs = millis(); }
    else delay(2);
    feedWatchdog();
  }
}

void sendText(const uint8_t *data, size_t length) {
  Serial.printf("\n@FILE %u %lu\n", static_cast<unsigned>(length),
                static_cast<unsigned long>(esp_rom_crc32_le(0, data, length)));
  sendBytes(data, length);
  Serial.println("\n@END");
}

void sendPlanFile() {
  File file = LittleFS.open(PLAN_PATH, "r");
  const size_t length = file ? file.size() : 0;
  uint8_t *data = length && length <= PlanData::MAX_FILE_BYTES ? static_cast<uint8_t *>(malloc(length)) : nullptr;
  if (data && file.read(data, length) == length) sendText(data, length);
  else Serial.println("\n@ERR there is no readable /plan.json; try: plan reset");
  free(data);
  if (file) file.close();
}

// Shows a changed plan at once. Running timers keep their length.
void onPlanChanged() {
  clearDayEndCache();
  if (state == State::CHECKLIST && !listStep()) listPos = 0;
  if (timerMode != TimerMode::NONE) timerLastRenderedMinute = UINT32_MAX;
  else if (state == State::CHECKLIST) transition(State::CHECKLIST);
  else if (state != State::RESUME_STEP) showMessage(currentMessage);
}

bool resetDayPlan() {
  if (!writeDefaultPlan()) return false;
  loadDayPlan();
  onPlanChanged();
  return planFromFile;
}

void printPlanStatus() {
  Serial.printf("[plan] Active: %s%s%s\n", planFromFile ? "/plan.json" : "built-in default",
                planProblem.length() ? " | problem: " : "", planProblem.c_str());
  Serial.printf("[plan] Today: %s | work until %s | wake %s\n", todayActivity().name,
                formatClock(workCutoff()).c_str(), formatClock(planToday(PlanData::T_WAKE)).c_str());
}

// "plan ..." and "music put|info". Returns false for other commands.
bool handleTransferCommand(const String &lower) {
  unsigned size = 0;
  unsigned long crc = 0;
  const bool planPut = sscanf(lower.c_str(), "plan put %u %lu", &size, &crc) == 2;
  const bool musicPut = !planPut && sscanf(lower.c_str(), "music put %u %lu", &size, &crc) == 2;

  if (lower == "plan" || lower == "plan status") {
    printPlanStatus();
  } else if (lower == "plan get") {
    sendPlanFile();
  } else if (lower == "plan factory") {
    sendText(reinterpret_cast<const uint8_t *>(DEFAULT_PLAN), strlen(DEFAULT_PLAN));
  } else if (lower == "plan reset") {
    Serial.println(resetDayPlan() ? "\n@OK default plan restored" : "\n@ERR could not write /plan.json");
  } else if (lower == "music info") {
    File file = LittleFS.open(MUSIC_PATH, "r");
    Serial.printf("\n@OK music %u bytes | free %u bytes\n", static_cast<unsigned>(file ? file.size() : 0),
                  static_cast<unsigned>(LittleFS.totalBytes() - LittleFS.usedBytes()));
    if (file) file.close();
  } else if (planPut || musicPut) {
    if (isAlarmState()) { Serial.println("\n@ERR an alarm is ringing"); return true; }
    if (size == 0 || size > (planPut ? PlanData::MAX_FILE_BYTES : MUSIC_MAX_BYTES)) {
      Serial.println(planPut ? "\n@ERR the plan limit is 24 KB" : "\n@ERR the music limit is 6 MB");
      return true;
    }
    closeSettingsMenu();
    speakerStop(); // Stops a music test, which holds the file open.
    LittleFS.remove(UPLOAD_PATH);
    if (receiveUpload(size, crc, planPut ? "Receiving plan" : "Receiving music")) {
      String error;
      if (planPut) {
        if (!usePlanFile(UPLOAD_PATH, error)) uploadError(error.c_str()); // The old plan stays.
        else if (!LittleFS.rename(UPLOAD_PATH, PLAN_PATH)) {
          uploadError("could not replace /plan.json");
          loadDayPlan();
        } else {
          planFromFile = true;
          planProblem = "";
          onPlanChanged();
          Serial.println("\n@OK plan saved and active");
        }
      } else if (!looksLikeMp3(UPLOAD_PATH)) {
        uploadError("this is not a playable MP3 file");
      } else if (!LittleFS.rename(UPLOAD_PATH, MUSIC_PATH)) { // Replaces in one step.
        uploadError("could not replace the music");
      } else {
        wakeMusicFailed = false;
        Serial.println("\n@OK music saved");
      }
    }
    renderLcd();
    lastUserActivityMs = millis();
  } else {
    return false;
  }
  return true;
}
