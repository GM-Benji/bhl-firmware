#pragma once
#include <stdint.h>
typedef struct { uint64_t pin_bit_mask; int mode, pull_up_en; } gpio_config_t;
enum { GPIO_MODE_INPUT, GPIO_PULLUP_ENABLE=1 };
int gpio_get_level(int p); static inline int gpio_config(const gpio_config_t*c){return 0;}
