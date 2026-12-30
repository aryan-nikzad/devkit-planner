#include "music.h"
#include <LittleFS.h>
#include <driver/i2s_pdm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

namespace {
constexpr size_t INPUT_BYTES = 8 * 1024;
constexpr uint32_t TASK_STACK = 24 * 1024; // minimp3 keeps about 16 KB on the stack.
volatile bool running = false;
volatile bool stopRequested = false;
volatile bool brokeDown = false;
volatile uint8_t volume = 0;
i2s_chan_handle_t channel = nullptr;
File file;
mp3dec_t decoder;
uint8_t input[INPUT_BYTES];
mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];

// Position of the first audio byte (skips an ID3v2 tag and its cover art).
size_t audioStart() {
  uint8_t h[10];
  file.seek(0);
  if (file.read(h, 10) != 10 || memcmp(h, "ID3", 3) != 0) return 0;
  return 10 + ((h[6] & 0x7FUL) << 21) + ((h[7] & 0x7FUL) << 14) + ((h[8] & 0x7FUL) << 7) + (h[9] & 0x7FUL) +
         ((h[5] & 0x10) ? 10 : 0);
}

void playTask(void *) {
  const size_t first = audioStart();
  uint32_t rate = 44100;
  size_t have = 0;
  bool decodedThisPass = false;
  mp3dec_init(&decoder);
  file.seek(first);

  while (!stopRequested) {
    if (have < INPUT_BYTES / 2) have += file.read(input + have, INPUT_BYTES - have);
    mp3dec_frame_info_t info{};
    const int samples = have ? mp3dec_decode_frame(&decoder, input, static_cast<int>(have), pcm, &info) : 0;
    if (info.frame_bytes > 0) {
      have -= info.frame_bytes;
      memmove(input, input + info.frame_bytes, have);
    } else if (file.available()) {
      if (have) memmove(input, input + 1, --have); // Damaged data: move on.
    } else {                                       // End of track: loop.
      if (!decodedThisPass) { brokeDown = true; break; }
      decodedThisPass = false;
      have = 0;
      mp3dec_init(&decoder);
      file.seek(first);
    }
    if (samples <= 0) { if (info.frame_bytes == 0) vTaskDelay(1); continue; }
    decodedThisPass = true;

    if (static_cast<uint32_t>(info.hz) != rate) {
      rate = info.hz;
      i2s_pdm_tx_clk_config_t clock = I2S_PDM_TX_CLK_DAC_DEFAULT_CONFIG(rate);
      i2s_channel_disable(channel);
      i2s_channel_reconfig_pdm_tx_clock(channel, &clock);
      i2s_channel_enable(channel);
    }
    const int32_t gain = volume;
    for (int i = 0; i < samples; ++i) { // Mono mix, then volume.
      const int32_t mono = info.channels == 2 ? (pcm[2 * i] + pcm[2 * i + 1]) / 2 : pcm[i];
      pcm[i] = static_cast<mp3d_sample_t>(mono * gain / 100);
    }
    size_t written = 0;
    if (i2s_channel_write(channel, pcm, samples * sizeof(mp3d_sample_t), &written, 1000) != ESP_OK) {
      brokeDown = true;
      break;
    }
  }
  file.close();
  i2s_channel_disable(channel);
  i2s_del_channel(channel);
  channel = nullptr;
  running = false;
  vTaskDelete(nullptr);
}
}

namespace Music {
bool start(uint8_t pin, const char *path, uint8_t volumePercent, void (*beforeOutput)()) {
  if (running) return true;
  brokeDown = false;
  stopRequested = false;
  volume = volumePercent;
  file = LittleFS.open(path, "r");
  if (!file || file.isDirectory() || file.size() < 1024) { brokeDown = true; if (file) file.close(); return false; }

  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER); // PDM TX is I2S0 only.
  chan.auto_clear = true;
  i2s_pdm_tx_config_t config{};
  config.clk_cfg = I2S_PDM_TX_CLK_DAC_DEFAULT_CONFIG(44100);
  config.slot_cfg = I2S_PDM_TX_SLOT_PCM_FMT_DAC_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  config.gpio_cfg.clk = I2S_GPIO_UNUSED;
  config.gpio_cfg.dout = static_cast<gpio_num_t>(pin);
  bool ok = i2s_new_channel(&chan, &channel, nullptr) == ESP_OK;
  if (ok && beforeOutput) beforeOutput(); // Last moment before I2S takes the pin.
  ok = ok && i2s_channel_init_pdm_tx_mode(channel, &config) == ESP_OK;
  ok = ok && i2s_channel_enable(channel) == ESP_OK;
  running = ok;
  ok = ok && xTaskCreatePinnedToCore(playTask, "music", TASK_STACK, nullptr, 3, nullptr, 0) == pdPASS;
  if (!ok) {
    if (channel) { i2s_channel_disable(channel); i2s_del_channel(channel); channel = nullptr; }
    file.close();
    running = false;
    brokeDown = true;
  }
  return ok;
}

void stop() {
  stopRequested = true;
  for (int i = 0; i < 300 && running; ++i) vTaskDelay(pdMS_TO_TICKS(5));
}

bool active() { return running; }
bool failed() { return brokeDown; }
void setVolume(uint8_t percent) { volume = percent; }
}
