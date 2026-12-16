#pragma once
#include <stddef.h>
typedef int uart_port_t; typedef int esp_err_t;
#define ESP_OK 0
#define UART_NUM_1 1
#define UART_PIN_NO_CHANGE -1
typedef struct {int baud_rate,data_bits,parity,stop_bits,flow_ctrl,source_clk;} uart_config_t;
enum {UART_DATA_8_BITS,UART_PARITY_DISABLE,UART_STOP_BITS_1,UART_HW_FLOWCTRL_DISABLE,UART_SCLK_DEFAULT};
int uart_write_bytes(int,const void*,size_t); int uart_read_bytes(int,void*,size_t,int);
static inline int uart_driver_install(int a,int b,int c,int d,void*e,int f){return 0;}
static inline int uart_param_config(int a,const uart_config_t*c){return 0;}
static inline int uart_set_pin(int a,int b,int c,int d,int e){return 0;}
