#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void mgps4_system_init(void);

void mgps4_log(const char *format, ...);
void mgps4_log_text(const char *text);

bool mgps4_pad_read(uint32_t *buttons, uint8_t sticks[4], uint8_t triggers[2]);
void mgps4_pad_vibrate(uint8_t large, uint8_t small);

#define MGPS4_IME_MAX_LENGTH 64
#define MGPS4_IME_RUNNING (-1)
#define MGPS4_IME_CLOSED (-2)
bool mgps4_ime_open(const uint16_t *title, const uint16_t *text, int maxLength);
int mgps4_ime_poll(uint16_t *text, int capacity);

int mgps4_message_box(const char *text, const char *button1, const char *button2);

#ifdef __cplusplus
}
#endif
