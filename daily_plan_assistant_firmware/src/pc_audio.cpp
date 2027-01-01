#include "pc_audio.h"
#include <USB.h>
#include <USBAudioCard.h>
#include <driver/i2s_pdm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>
#include "tusb.h"

namespace {
constexpr uint32_t RATE = 48000;
constexpr size_t BLOCK = 96;                        // 2 ms of mono samples.
constexpr size_t TARGET_BYTES = RATE / 50 * 2;      // Keep about 20 ms buffered.
constexpr size_t MARGIN_BYTES = RATE / 125 * 2;     // +- 8 ms before correcting.
constexpr size_t BUFFER_BYTES = 4 * TARGET_BYTES;
constexpr int16_t SILENCE_LIMIT = 4;                // Below this it is silence.

USBAudioCard *card = nullptr;  // Created only in speaker mode: it registers itself.
StreamBufferHandle_t stream = nullptr;
i2s_chan_handle_t channel = nullptr;
volatile bool running = false;
volatile bool stopRequested = false;
volatile bool accepting = false;
volatile bool heardSound = false;
volatile uint32_t lastSoundMs = 0;
volatile uint8_t gain = 0;

// Runs in the USB audio task: never blocks. Stereo 16-bit in, mono out.
void onData(void *data, uint16_t length) {
  card->applyVolume(data, length);  // The PC's volume and mute.
  const int16_t *in = static_cast<const int16_t *>(data);
  size_t frames = length / 4;
  int16_t mono[BLOCK];
  while (frames > 0) {
    const size_t count = frames < BLOCK ? frames : BLOCK;
    const int32_t level = gain;
    for (size_t i = 0; i < count; ++i, in += 2) {
      const int32_t mixed = (static_cast<int32_t>(in[0]) + in[1]) / 2;
      if (mixed > SILENCE_LIMIT || mixed < -SILENCE_LIMIT) {
        lastSoundMs = millis();
        heardSound = true;
      }
      mono[i] = static_cast<int16_t>(mixed * level / 100);
    }
    if (accepting) xStreamBufferSend(stream, mono, count * 2, 0);  // Full: drop.
    frames -= count;
  }
}

// The computer's clock and ours differ a little. One sample is dropped or
// repeated per block when the buffer drifts away from its target.
void outputTask(void *) {
  int16_t block[BLOCK + 1];
  bool primed = false;
  while (!stopRequested) {
    const size_t fill = xStreamBufferBytesAvailable(stream);
    if (!primed && fill >= TARGET_BYTES) primed = true;
    size_t samples = primed ? xStreamBufferReceive(stream, block, BLOCK * 2, 0) / 2 : 0;
    if (samples == 0) {
      primed = false;
      memset(block, 0, BLOCK * 2);
      samples = BLOCK;
    } else if (fill > TARGET_BYTES + MARGIN_BYTES && samples > 1) {
      --samples;
    } else if (fill + MARGIN_BYTES < TARGET_BYTES) {
      block[samples] = block[samples - 1];
      ++samples;
    }
    size_t written = 0;
    if (i2s_channel_write(channel, block, samples * 2, &written, 100) != ESP_OK) vTaskDelay(1);
  }
  running = false;
  vTaskDelete(nullptr);
}

void deleteChannel() {
  if (!channel) return;
  i2s_channel_disable(channel);
  i2s_del_channel(channel);
  channel = nullptr;
}
}

namespace PcAudio {
bool begin() {
  stream = xStreamBufferCreate(BUFFER_BYTES, 2);
  if (!stream) return false;
  card = new USBAudioCard(RATE, UAC_BPS_16, UAC_SPK_STEREO, UAC_MIC_NONE);
  card->onData(onData);
  if (!card->begin()) return false;
  USB.PID(0x4010);  // Not the serial port's ID, so the computer keeps them apart.
  USB.productName("Daily Plan Speaker");
  return USB.begin();
}

void disconnect() {
  accepting = false;
  if (card && tud_inited()) tud_disconnect();
}

bool openOutput(uint8_t pin, void (*beforeOutput)()) {
  if (running) return true;
  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);  // PDM TX is I2S0 only.
  chan.auto_clear = true;
  chan.dma_desc_num = 4;
  chan.dma_frame_num = BLOCK;  // About 8 ms of delay in the DMA.
  i2s_pdm_tx_config_t config{};
  config.clk_cfg = I2S_PDM_TX_CLK_DAC_DEFAULT_CONFIG(RATE);
  config.slot_cfg = I2S_PDM_TX_SLOT_PCM_FMT_DAC_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  config.gpio_cfg.clk = I2S_GPIO_UNUSED;
  config.gpio_cfg.dout = static_cast<gpio_num_t>(pin);
  bool ok = i2s_new_channel(&chan, &channel, nullptr) == ESP_OK;
  if (ok && beforeOutput) beforeOutput();
  ok = ok && i2s_channel_init_pdm_tx_mode(channel, &config) == ESP_OK;
  ok = ok && i2s_channel_enable(channel) == ESP_OK;
  if (ok) {
    xStreamBufferReset(stream);
    stopRequested = false;
    running = true;
    ok = xTaskCreatePinnedToCore(outputTask, "pcaudio", 4096, nullptr, 4, nullptr, 0) == pdPASS;
  }
  if (!ok) {
    running = false;
    deleteChannel();
    return false;
  }
  accepting = true;
  return true;
}

void closeOutput() {
  accepting = false;
  stopRequested = true;
  for (int i = 0; i < 100 && running; ++i) vTaskDelay(pdMS_TO_TICKS(5));
  deleteChannel();
}

void setGain(uint8_t percent) { gain = percent; }
bool playing(uint32_t holdMs) { return connected() && heardSound && millis() - lastSoundMs < holdMs; }
// Some mixers mute the two channels rather than the master.
bool muted() {
  return card && (card->mute(UAC_CHAN_MASTER) || (card->mute(UAC_CHAN_LEFT) && card->mute(UAC_CHAN_RIGHT)));
}
bool connected() { return card && tud_mounted() && !tud_suspended(); }
}
