#pragma once
#include <stdint.h>
typedef void *QueueHandle_t;
#define pdMS_TO_TICKS(x) (x)
void vTaskDelay(uint32_t ms);
static inline int xTaskCreatePinnedToCore(void(*f)(void*),const char*n,int s,void*a,int p,void*h,int c){return 1;}
