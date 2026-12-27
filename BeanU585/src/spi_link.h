#pragma once
#include <stdbool.h>
void spi_link_irq(void);
bool spi_link_pending(void);
extern volatile unsigned spi_errors, spi_requests, spi_slow;
void spi_link_init(void);
void spi_link_poll(void);
void spi_link_release(void);
