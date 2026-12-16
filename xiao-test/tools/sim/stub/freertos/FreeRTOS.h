#pragma once
#include <stdint.h>
typedef void *QueueHandle_t; typedef void *SemaphoreHandle_t; typedef int BaseType_t;
#define portMAX_DELAY 0xffffffff
#define pdMS_TO_TICKS(x) (x)
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void){return (void*)1;}
#define xSemaphoreTake(a,b) 1
#define xSemaphoreGive(a) 1
