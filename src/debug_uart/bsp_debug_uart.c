/*
 * bsp_debug_uart.c
 *
 *  通用 UART 底层收发驱动实现
 */

#include "hal_data.h"
#include "config.h"
#include "stdio.h"
#include <stdbool.h>
#include "debug_uart/bsp_debug_uart.h"

#define RX_RING_SIZE            (128U)  /* 接收环形缓冲大小 (2 的幂) */
#define UART_TX_WAIT_TIMEOUT_LOOP   (2000000UL)

static volatile uint8_t s_rx_char;                   /* 单字节接收目标 (每次 Read 1 字节) */
static volatile uint8_t s_rx_ring[RX_RING_SIZE];     /* 接收环形缓冲 (中断写入) */
static volatile uint8_t s_rx_head = 0U;              /* 环形缓冲写指针 (中断推进) */
static volatile uint8_t s_rx_tail = 0U;              /* 环形缓冲读指针 (主循环推进) */
static volatile bool    uart_send_complete_flag = true;
static volatile bool    s_uart_enabled = false;      /* 串口当前是否使能 (关闭时静默丢弃发送) */

/* 串口初始化 */
void Debug_UART9_Init(void)
{
    fsp_err_t err = R_SCI_UART_Open(&g_uart9_ctrl, &g_uart9_cfg);
    assert(FSP_SUCCESS == err);
    err = R_SCI_UART_Read(&g_uart9_ctrl, (uint8_t *)&s_rx_char, 1U);
    assert(FSP_SUCCESS == err);

    s_uart_enabled = true;
}

/* ----------------------------------------------------------------------
 *  关闭串口并让出 TX/RX 引脚 (改为输入高阻, Hanger 不再驱动串口线,
 *  使串口模块能直接与 LDM 通信)。
 *  幂等: 已关闭时直接返回。关闭后清空接收环形缓冲, 避免恢复后残留旧数据。
 * ---------------------------------------------------------------------- */
void uart9_disable(void)
{
    if (!s_uart_enabled)
    {
        return;   /* 已关闭 */
    }

    /* 关闭 SCI1 模块 (停收发、断中断、下电) */
    R_SCI_UART_Close(&g_uart9_ctrl);

    /* 释放 TXD/RXD 为输入高阻, 让出总线给串口模块 */
    R_IOPORT_PinCfg(&g_ioport_ctrl, UART_TXD_PIN, IOPORT_CFG_PORT_DIRECTION_INPUT);
    R_IOPORT_PinCfg(&g_ioport_ctrl, UART_RXD_PIN, IOPORT_CFG_PORT_DIRECTION_INPUT);

    /* 清空接收缓冲 */
    s_rx_head = 0U;
    s_rx_tail = 0U;

    s_uart_enabled = false;
}

/* ----------------------------------------------------------------------
 *  恢复串口 (TX/RX 引脚改回 SCI1 外设模式并重新打开 + 重新武装接收)。
 *  幂等: 已使能时直接返回。
 * ---------------------------------------------------------------------- */
void uart9_enable(void)
{
    fsp_err_t err;

    if (s_uart_enabled)
    {
        return;   /* 已使能 */
    }

    /* 恢复 TXD/RXD 为 SCI1 外设模式 */
    R_IOPORT_PinCfg(&g_ioport_ctrl, UART_TXD_PIN, (IOPORT_CFG_PERIPHERAL_PIN | IOPORT_PERIPHERAL_SCI1_3_5_7_9));
    R_IOPORT_PinCfg(&g_ioport_ctrl, UART_RXD_PIN, (IOPORT_CFG_PERIPHERAL_PIN | IOPORT_PERIPHERAL_SCI1_3_5_7_9));

    /* 重新打开串口并武装接收 */
    err = R_SCI_UART_Open(&g_uart9_ctrl, &g_uart9_cfg);
    assert(FSP_SUCCESS == err);
    err = R_SCI_UART_Read(&g_uart9_ctrl, (uint8_t *)&s_rx_char, 1U);
    assert(FSP_SUCCESS == err);

    s_uart_enabled = true;
}

/* ----------------------------------------------------------------------
 *  接收一个字节: 压入环形缓冲 (满则丢弃), 并重新武装下一次接收。
 *  关键: 每收到一字节都立即重新 Read, 避免「一行就绪即停」造成接收空窗,
 *        否则外部 MCU 持续回传测量数据时会触发溢出 (overrun) 导致接收卡死。
 * ---------------------------------------------------------------------- */
static void uart_rx_push(uint8_t c)
{
    uint8_t next = (uint8_t)((s_rx_head + 1U) % RX_RING_SIZE);

    if (next != s_rx_tail)      /* 缓冲未满才写入, 满则丢弃该字节 */
    {
        s_rx_ring[s_rx_head] = c;
        s_rx_head            = next;
    }

    (void)R_SCI_UART_Read(&g_uart9_ctrl, (uint8_t *)&s_rx_char, 1U);
}

/* 串口回调 */
void debug_uart9_callback(uart_callback_args_t *p_args)
{
    switch (p_args->event)
    {
        case UART_EVENT_RX_COMPLETE:    /* 单字节接收完成 (正常路径) */
            uart_rx_push(s_rx_char);
            break;

        case UART_EVENT_RX_CHAR:        /* 无未决 Read 时直接给出字符 (兜底) */
            uart_rx_push((uint8_t)p_args->data);
            break;

        case UART_EVENT_TX_COMPLETE:
            uart_send_complete_flag = true;
            break;

        /* 接收错误 (过载/帧/校验): 丢弃错误字节并重新武装接收, 兜底避免 RX 永久卡死 */
        case UART_EVENT_ERR_OVERFLOW:
        case UART_EVENT_ERR_FRAMING:
        case UART_EVENT_ERR_PARITY:
            (void)R_SCI_UART_Read(&g_uart9_ctrl, (uint8_t *)&s_rx_char, 1U);
            break;

        default:
            break;
    }
}

/* 阻塞发送字符串 */
void uart9_send_blocking(const char *msg)
{
    if ((NULL == msg) || ('\0' == msg[0]))
    {
        return;
    }

    Debug_UART9_SendBlocking((const uint8_t *)msg, (uint32_t)strlen(msg));
}

/* 阻塞发送指定长度字节 */
void Debug_UART9_SendBlocking(const uint8_t *data, uint32_t length)
{
    if (!s_uart_enabled)
    {
        return;   /* 串口已关闭 (总线让出中), 静默丢弃 */
    }

    if ((NULL == data) || (0U == length))
    {
        return;
    }

    uart_send_complete_flag = false;
    R_SCI_UART_Write(&g_uart9_ctrl, (uint8_t *)data, length);
    uint32_t timeout = UART_TX_WAIT_TIMEOUT_LOOP;
    while ((!uart_send_complete_flag) && (timeout > 0U))
    {
        timeout--;
        __NOP();
    }
}

/* 环形缓冲中是否已含一个完整行 (以 '\n' 或 '\r' 结尾) */
bool uart9_line_ready(void)
{
    uint8_t i = s_rx_tail;

    while (i != s_rx_head)
    {
        uint8_t c = s_rx_ring[i];

        if (('\n' == c) || ('\r' == c))
        {
            return true;
        }

        i = (uint8_t)((i + 1U) % RX_RING_SIZE);
    }

    return false;
}

/* 从环形缓冲取走一行 (去掉换行符), 超出 max-1 的字符丢弃 */
void uart9_get_line(char *out, uint8_t max)
{
    uint8_t n = 0U;

    if ((NULL == out) || (0U == max))
    {
        return;
    }

    while (s_rx_tail != s_rx_head)
    {
        uint8_t c = s_rx_ring[s_rx_tail];

        /* 先消费该字节 (读指针推进) */
        s_rx_tail = (uint8_t)((s_rx_tail + 1U) % RX_RING_SIZE);

        if (('\n' == c) || ('\r' == c))
        {
            break;      /* 行结束 */
        }

        if (n < (max - 1U))
        {
            out[n] = (char)c;
            n++;
        }
    }

    out[n] = '\0';
}

/* ----------------------------------------------------------------------
 *  环形缓冲中是否包含指定子串 (字节级匹配, 不消费数据)。
 *  用于匹配无换行结尾的回应 (如 LDM 关机确认 "Power off...")。
 * ---------------------------------------------------------------------- */
bool uart9_buffer_has(const char *needle)
{
    uint8_t nlen;
    uint8_t i;

    if (NULL == needle)
    {
        return false;
    }

    nlen = (uint8_t)strlen(needle);
    if (0U == nlen)
    {
        return false;
    }

    i = s_rx_tail;
    while (i != s_rx_head)
    {
        uint8_t j     = i;
        uint8_t k     = 0U;
        bool    match = true;

        while (k < nlen)
        {
            if (j == s_rx_head)              /* 剩余不足 needle 长度 */
            {
                match = false;
                break;
            }
            if (s_rx_ring[j] != (uint8_t)needle[k])
            {
                match = false;
                break;
            }
            j = (uint8_t)((j + 1U) % RX_RING_SIZE);
            k++;
        }

        if (match)
        {
            return true;
        }
        i = (uint8_t)((i + 1U) % RX_RING_SIZE);
    }

    return false;
}

/* 清空接收环形缓冲 */
void uart9_buffer_clear(void)
{
    s_rx_head = 0U;
    s_rx_tail = 0U;
}
