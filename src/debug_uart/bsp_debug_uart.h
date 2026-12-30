/*
 * bsp_debug_uart.h
 *
 *  通用 UART 底层收发驱动接口
 */

#ifndef _BSP_DEBUG_UART_H_
#define _BSP_DEBUG_UART_H_

#include "stdio.h"
#include "hal_data.h"
#include <stdbool.h>

void Debug_UART9_Init(void);
void debug_uart9_callback(uart_callback_args_t *p_args);

/* 关闭串口并释放引脚 (TXD/RXD 改回输入高阻, 让出 UART 总线给外部设备) */
void uart9_disable(void);
/* 恢复串口 (引脚改回外设模式并重新打开) */
void uart9_enable(void);

/* 阻塞发送字符串 */
void uart9_send_blocking(const char *msg);
/* 阻塞发送指定长度字节 */
void Debug_UART9_SendBlocking(const uint8_t *data, uint32_t length);

/* 串口接收一行 (数字或指令字符串, 以回车结束), 非阻塞 */
bool uart9_line_ready(void);
void uart9_get_line(char *out, uint8_t max);

/* 环形缓冲中是否包含指定子串 (字节级匹配, 不消费数据)。
 * 用于匹配无换行结尾的回应 (如 LDM 关机确认 "Power off...")。 */
bool uart9_buffer_has(const char *needle);
/* 清空接收环形缓冲 */
void uart9_buffer_clear(void);

#endif /* DEBUG_UART_BSP_DEBUG_UART_H_ */
