#pragma once
#include <Arduino.h>

// MP3 playback from LittleFS as PDM on one GPIO, in its own task.
namespace Music {
bool start(uint8_t pin, const char *path, uint8_t volumePercent,
           void (*beforeOutput)() = nullptr); // false: cannot play.
void stop();                  // Returns after the task has released the pin.
bool active();
bool failed();                // The last start() could not produce sound.
void setVolume(uint8_t percent);
}
