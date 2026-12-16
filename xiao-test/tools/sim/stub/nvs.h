#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int nvs_handle_t; typedef int esp_err_t;
#define ESP_OK 0
#define NVS_READWRITE 1
#define NVS_READONLY 0
static inline esp_err_t nvs_open(const char*a,int m,nvs_handle_t*h){return -1;}
static inline esp_err_t nvs_set_blob(nvs_handle_t h,const char*k,const void*v,size_t n){return 0;}
static inline esp_err_t nvs_get_blob(nvs_handle_t h,const char*k,void*v,size_t*n){return -1;}
static inline esp_err_t nvs_commit(nvs_handle_t h){return 0;}
static inline void nvs_close(nvs_handle_t h){}
