#pragma once
#include <Arduino.h>

// PC speaker mode: a USB sound card whose sound goes out as PDM on one GPIO.
// The amplifier relay and the ownership of the pin are handled by the caller.
namespace PcAudio {
bool begin();       // Takes the USB port: the serial port is gone until a restart.
void disconnect();  // Unplugs from the computer before a restart.

// Takes the pin. `beforeOutput` runs just before I2S drives it (soft start).
bool openOutput(uint8_t pin, void (*beforeOutput)() = nullptr);
void closeOutput();  // Returns after the output task has released the pin.

void setGain(uint8_t percent);  // Device limit, on top of the PC's volume.
bool playing(uint32_t holdMs);  // Sound arrived during the last holdMs.
bool muted();                   // Muted on the computer.
bool connected();               // A computer is using the sound card.
}
