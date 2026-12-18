#pragma once

// ---------------------------------------------------------------------------
// Output / input pins for the alert hardware.
//
// The OV5640 DVP bus owns 13 pins: XCLK 15, SIOD 4, SIOC 5, D7..D0 =
// 16,17,18,12,10,8,9,11, VSYNC 6, HREF 7, PCLK 13. Everything below avoids
// those, plus:
//   * 26-37   octal flash + PSRAM on the N16R8 module (unusable as GPIO)
//   * 19, 20  native USB-Serial-JTAG (would break flashing/monitor)
//   * 43, 44  UART0 console
//   * 0, 3, 45, 46  strapping / boot pins
//
// Remaining safe pins: 1, 2, 14, 21, 38-42, 47, 48.
// Change these four numbers if the carrier board disagrees; nothing else in
// the firmware hard-codes a pin.
// ---------------------------------------------------------------------------

#include "driver/gpio.h"

namespace board {

constexpr gpio_num_t PIN_BUZZER = GPIO_NUM_21;
constexpr gpio_num_t PIN_LED_RED = GPIO_NUM_47;
constexpr gpio_num_t PIN_LED_GREEN = GPIO_NUM_48;
constexpr gpio_num_t PIN_BTN_ACK = GPIO_NUM_14;
/// Second acknowledge input: the BOOT button every ESP32-S3 devkit already has,
/// wired to GND in exactly the same way. On a bare board with no button
/// soldered there is otherwise no way to answer the buzzer, so the most
/// important half of the alarm chain - that it can be silenced - would be
/// untestable. It is a strapping pin, but that only matters at reset: pressing
/// it while the firmware runs enters download mode at the *next* reset, never
/// during this session.
constexpr gpio_num_t PIN_BTN_BOOT = GPIO_NUM_0;

/// Drive polarity. An active buzzer on an NPN transistor, or a bare piezo
/// across the pin and GND, both work with active-high.
constexpr bool BUZZER_ACTIVE_HIGH = true;

/// The acknowledge button is wired from the pin to GND, so the internal
/// pull-up is what keeps it released when not pressed.
constexpr int BTN_ACK_PRESSED_LEVEL = 0;

} // namespace board
