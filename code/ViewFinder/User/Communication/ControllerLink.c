#include "ControllerLink.h"

#include <stdbool.h>
#include <string.h>

#include "Board/PIN.h"
#include "Events/AppEvents.h"

#define CONTROLLER_BAUD_RATE 460800U
#define RANGE_FRAME_SIZE     7U
#define RANGE_QUEUE_SIZE     8U
#define FOCUS_COMMAND        0x10U
#define DISPLAY_MODE_COMMAND 0x11U
#define TELEMETRY_STALE_MS   500U

static const uint8_t probe_request[] = {0x5a, 0x0a, 0x02, 0x02, 0x00, 0xf1};
static const uint8_t probe_reply[] = {0x55, 0xaa, 0x01, 0x01, 0x01, 0xfc};
static uint8_t rx_frame[5U + UINT8_MAX];
static unsigned rx_size;
static uint32_t last_byte_ms;
static volatile uint32_t focus_mm;
static volatile uint32_t focus_received_ms;
static volatile finder_mode_t display_mode = FINDER_MODE_FOCUS;
static volatile uint32_t mode_received_ms;

/* SDM50 RX and controller USART handlers have equal priority and cannot preempt each other. */
static volatile uint8_t pending_replies;
static volatile bool probe_received;
static volatile uint8_t range_queue[RANGE_QUEUE_SIZE][RANGE_FRAME_SIZE];
static volatile uint8_t range_head;
static volatile uint8_t range_tail;
static uint8_t tx_offset;
static bool sending_reply;

void USART4_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void USART5_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

void ControllerLink_Init(void)
{
    USART_InitTypeDef uart = {
        .USART_BaudRate = CONTROLLER_BAUD_RATE,
        .USART_WordLength = USART_WordLength_8b,
        .USART_StopBits = USART_StopBits_1,
        .USART_Parity = USART_Parity_No,
        .USART_Mode = USART_Mode_Tx,
        .USART_HardwareFlowControl = USART_HardwareFlowControl_None,
    };

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_USART4 | RCC_PB1Periph_USART5, ENABLE);
    USART_Init(TXD1_USART, &uart);
    uart.USART_Mode = USART_Mode_Rx;
    USART_Init(RXD1_USART, &uart);
    USART_Cmd(TXD1_USART, ENABLE);
    USART_Cmd(RXD1_USART, ENABLE);

    NVIC_SetPriority(USART4_IRQn, 0);
    NVIC_SetPriority(USART5_IRQn, 0);
    NVIC_EnableIRQ(USART4_IRQn);
    NVIC_EnableIRQ(USART5_IRQn);
    USART_ITConfig(RXD1_USART, USART_IT_RXNE, ENABLE);
}

void ControllerLink_ReportRange(uint16_t distance_mm)
{
    const uint8_t next = (range_head + 1U) % RANGE_QUEUE_SIZE;
    if (!probe_received || next == range_tail) {
        return;
    }

    volatile uint8_t *frame = range_queue[range_head];
    frame[0] = 0x55;
    frame[1] = 0xaa;
    frame[2] = 0x0f;
    frame[3] = 2;
    frame[4] = (uint8_t)distance_mm;
    frame[5] = (uint8_t)(distance_mm >> 8);
    frame[6] = (uint8_t)~(frame[2] + frame[3] + frame[4] + frame[5]);
    range_head = next;
    USART_ITConfig(TXD1_USART, USART_IT_TXE, ENABLE);
}

uint32_t ControllerLink_FocusDistance(void)
{
    NVIC_DisableIRQ(USART4_IRQn);
    if (AppEvents_NowMs() - focus_received_ms >= TELEMETRY_STALE_MS) focus_mm = 0;
    const uint32_t distance = focus_mm;
    NVIC_EnableIRQ(USART4_IRQn);
    return distance;
}

finder_mode_t ControllerLink_DisplayMode(void)
{
    NVIC_DisableIRQ(USART4_IRQn);
    if (AppEvents_NowMs() - mode_received_ms >= TELEMETRY_STALE_MS) {
        display_mode = FINDER_MODE_FOCUS;
    }
    const finder_mode_t mode = display_mode;
    NVIC_EnableIRQ(USART4_IRQn);
    return mode;
}

/* Return 0 for an incomplete candidate or 1 to discard an invalid prefix. */
static unsigned ConsumeControllerFrame(const uint8_t *data, unsigned size, uint32_t now)
{
    if (data[0] == probe_request[0]) {
        const unsigned prefix = size < sizeof(probe_request) ? size : sizeof(probe_request);
        if (memcmp(data, probe_request, prefix) != 0) return 1;
        if (size < sizeof(probe_request)) return 0;
        probe_received = true;
        if (pending_replies < UINT8_MAX) ++pending_replies;
        USART_ITConfig(TXD1_USART, USART_IT_TXE, ENABLE);
        return sizeof(probe_request);
    }
    if (data[0] != 0x55 || (size >= 2 && data[1] != 0xaa)) return 1;
    if (size < 4) return 0;
    if ((data[2] == FOCUS_COMMAND && data[3] != 4) ||
        (data[2] == DISPLAY_MODE_COMMAND && data[3] != 1)) return 1;
    const unsigned length = 5U + data[3];
    if (size < length) return 0;
    uint8_t sum = 0;
    for (unsigned i = 2; i < length; ++i) sum += data[i];
    if (sum != 0xff) return 1;
    if (data[2] == FOCUS_COMMAND) {
        focus_mm = (uint32_t)data[4] | ((uint32_t)data[5] << 8) |
                   ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
        focus_received_ms = now;
    } else if (data[2] == DISPLAY_MODE_COMMAND && data[4] <= FINDER_MODE_INFO) {
        display_mode = (finder_mode_t)data[4];
        mode_received_ms = now;
    }
    return length;
}

void USART4_IRQHandler(void)
{
    const uint16_t rx_errors = USART_FLAG_ORE | USART_FLAG_FE |
                               USART_FLAG_NE | USART_FLAG_PE;
    const uint16_t status = RXD1_USART->STATR;
    if ((status & (USART_FLAG_RXNE | rx_errors)) == 0U) {
        return;
    }

    /* Reading STATR then DATAR clears the receive flags. */
    const uint8_t byte = (uint8_t)USART_ReceiveData(RXD1_USART);
    if ((status & rx_errors) != 0U) {
        rx_size = 0;
        return;
    }

    const uint32_t now = AppEvents_NowMs();
    if (now - last_byte_ms > 20U) rx_size = 0;
    last_byte_ms = now;
    rx_frame[rx_size++] = byte;
    unsigned offset = 0;
    while (offset < rx_size) {
        const unsigned consumed = ConsumeControllerFrame(rx_frame + offset, rx_size - offset, now);
        if (consumed == 0) break;
        offset += consumed;
    }
    if (offset != 0) {
        rx_size -= offset;
        if (rx_size != 0) memmove(rx_frame, rx_frame + offset, rx_size);
    }
}

void USART5_IRQHandler(void)
{
    if (tx_offset == 0U) {
        /* A probe reply takes priority at the next frame boundary. */
        sending_reply = pending_replies != 0U;
    }

    if (sending_reply) {
        USART_SendData(TXD1_USART, probe_reply[tx_offset++]);
        if (tx_offset == sizeof(probe_reply)) {
            tx_offset = 0;
            --pending_replies;
        }
    } else if (range_tail != range_head) {
        USART_SendData(TXD1_USART, range_queue[range_tail][tx_offset++]);
        if (tx_offset == RANGE_FRAME_SIZE) {
            tx_offset = 0;
            range_tail = (range_tail + 1U) % RANGE_QUEUE_SIZE;
        }
    }

    if (pending_replies == 0U && range_tail == range_head) {
        USART_ITConfig(TXD1_USART, USART_IT_TXE, DISABLE);
    }
}
