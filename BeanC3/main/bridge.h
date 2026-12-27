#pragma once
#include "protocol.h"

// All calls run serially on the NimBLE host. No shared transaction state across tasks.
void bridge_init(void);
size_t bridge_a4(const uint8_t *request, size_t len, uint8_t *out);
size_t bridge_status(uint8_t *out);
bool bridge_pair_display(bool active,uint32_t code);
bool bridge_command(const uint8_t *command, size_t len);
size_t bridge_file(const uint8_t *request, size_t len, uint8_t *out);
