#include "sdm50.h"

#include <string.h>

#include "PIN.h"
#include "driver/uart.h"
#include "driver/uhci.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#define RX_SIZE 64
#define COMMAND_TIMEOUT_MS 200
#define FRAME_GAP_US 20000
#define PROBE_ATTEMPTS 3
#define STALE_US 100000
#define FINDER_ID 0x01
#define FINDER_RANGE 0x0f
#define FINDER_FOCUS 0x10
#define FINDER_DISPLAY_MODE 0x11
#define FINDER_VERSION 0x01
#define FINDER_FOCUS_FRAME_SIZE 9
#define FINDER_MODE_FRAME_SIZE 6

static const char *TAG = "sdm50";
static uhci_controller_handle_t controller;
static TaskHandle_t rx_task;
static SemaphoreHandle_t command_lock;
static SemaphoreHandle_t command_ack;
static portMUX_TYPE sample_lock = portMUX_INITIALIZER_UNLOCKED;
static DMA_ATTR uint8_t rx_buffer[RX_SIZE];
static DMA_ATTR uint8_t tx_buffer[FINDER_FOCUS_FRAME_SIZE + FINDER_MODE_FRAME_SIZE];
static sdm50_sample_t latest = {.status = SDM50_WAITING};
static bool initialized;
static bool pending_command;
static uint8_t expected_mode;
static int64_t waiting_since_us;

/* 解析器只由 DMA ISR 使用；跨 DMA 分段保留半帧。 */
/* 取景器帧最多含 255 字节载荷，未知命令也按完整帧消费。 */
static uint8_t frame[5 + UINT8_MAX];
static size_t frame_size;
static int64_t last_rx_us;

/* 0 表示头部不完整，1 表示丢弃首字节，其他值为整帧长度。 */
static size_t candidate_length(const uint8_t *data, size_t size)
{
    switch (data[0]) {
    case 0x55:
        if (size < 2) return 0;
        if (data[1] != 0xaa) return 1;
        if (size < 4) return 0;
        if ((data[2] == FINDER_ID && data[3] != 1) ||
            (data[2] == FINDER_RANGE && data[3] != 2)) return 1;
        return 5U + data[3];
    case 0x5c:
        return 4;
    case 0x5a:
        if (size < 3) return 0;
        return data[2] == 2 || data[2] == 4 ? 4U + data[2] : 1;
    default:
        return 1;
    }
}

/* sample_lock held by the RX ISR. */
static void publish_distance(const uint8_t *bytes)
{
    const uint16_t distance = bytes[0] | ((uint16_t)bytes[1] << 8);
    latest.distance_mm = distance;
    latest.timestamp_us = esp_timer_get_time();
    ++latest.sequence;
    latest.status = distance < 50 ? SDM50_TOO_CLOSE :
                    distance < 50000 ? SDM50_VALID : SDM50_NO_TARGET;
}

static void accept_frame(const uint8_t *data, BaseType_t *woken)
{
    bool ack = false;
    portENTER_CRITICAL_ISR(&sample_lock);
    if (data[0] == 0x55) {
        if (data[2] == FINDER_ID) {
            if (latest.link == RANGE_LINK_UNKNOWN) {
                latest.finder_version = data[4];
                latest.link = data[4] == FINDER_VERSION ? RANGE_LINK_VIEWFINDER :
                                                          RANGE_LINK_INCOMPATIBLE;
                waiting_since_us = esp_timer_get_time();
            }
            ack = latest.link == RANGE_LINK_VIEWFINDER || latest.link == RANGE_LINK_INCOMPATIBLE;
        } else if (data[2] == FINDER_RANGE && latest.link == RANGE_LINK_VIEWFINDER) {
            publish_distance(data + 4);
        }
    } else if (latest.link == RANGE_LINK_UNKNOWN || latest.link == RANGE_LINK_SDM50) {
        if (data[0] == 0x5c) {
            latest.link = RANGE_LINK_SDM50;
            publish_distance(data + 1);
            ack = expected_mode == 2;
        } else if (data[1] == 0x8a && data[2] == 2 && data[4] == 0 &&
                   (data[3] == 0 || data[3] == 2)) {
            if (data[3] == 2) latest.link = RANGE_LINK_SDM50;
            latest.status = data[3] == 0 ? SDM50_STOPPED : SDM50_WAITING;
            waiting_since_us = esp_timer_get_time();
            ack = data[3] == expected_mode;
        }
    }
    ack = ack && pending_command;
    if (ack) pending_command = false;
    portEXIT_CRITICAL_ISR(&sample_lock);
    if (ack) xSemaphoreGiveFromISR(command_ack, woken);
}

static void parse_byte(uint8_t byte, BaseType_t *woken)
{
    frame[frame_size++] = byte;
    size_t offset = 0;
    while (offset < frame_size) {
        const uint8_t *data = frame + offset;
        const size_t available = frame_size - offset;
        const size_t required = candidate_length(data, available);
        if (required == 0 || available < required) break;
        if (required == 1) {
            ++offset;
            continue;
        }

        uint8_t sum = 0;
        for (size_t i = data[0] == 0x55 ? 2 : 1; i < required; ++i) {
            sum += data[i];
        }
        if (sum != 0xff) {
            portENTER_CRITICAL_ISR(&sample_lock);
            ++latest.checksum_errors;
            portEXIT_CRITICAL_ISR(&sample_lock);
            ++offset;
            continue;
        }
        accept_frame(data, woken);
        offset += required;
    }
    if (offset) {
        frame_size -= offset;
        if (frame_size) memmove(frame, frame + offset, frame_size);
    }
}

static bool on_receive(uhci_controller_handle_t handle,
                       const uhci_rx_event_data_t *event, void *context)
{
    (void)handle;
    (void)context;
    BaseType_t woken = pdFALSE;
    if (event->data == NULL) {
        frame_size = 0;
        portENTER_CRITICAL_ISR(&sample_lock);
        ++latest.rx_errors;
        latest.status = SDM50_RX_ERROR;
        portEXIT_CRITICAL_ISR(&sample_lock);
    } else if (event->recv_size) {
        const int64_t now = esp_timer_get_time();
        /* A maximum-length frame takes <6 ms on the wire. Discard a stalled
         * prefix before it can absorb the reply to the next probe. */
        if (frame_size && now - last_rx_us > FRAME_GAP_US) frame_size = 0;
        last_rx_us = now;
        for (size_t i = 0; i < event->recv_size; ++i) {
            parse_byte(event->data[i], &woken);
        }
    }
    if (event->flags.totally_received || event->data == NULL) {
        vTaskNotifyGiveFromISR(rx_task, &woken);
    }
    return woken == pdTRUE;
}

static void receive_task(void *argument)
{
    (void)argument;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* 同核运行，保证回调返回后才重新挂载；不在 ISR 调用普通驱动 API。 */
        esp_err_t result = uhci_receive(controller, rx_buffer, sizeof(rx_buffer));
        if (result != ESP_OK) {
            portENTER_CRITICAL(&sample_lock);
            ++latest.rx_errors;
            latest.status = SDM50_RX_ERROR;
            portEXIT_CRITICAL(&sample_lock);
            ESP_LOGE(TAG, "DMA receive stopped: %s", esp_err_to_name(result));
            vTaskSuspend(NULL);
        }
    }
}

esp_err_t sdm50_init(void)
{
    if (initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_ERR_NO_MEM;
    command_lock = xSemaphoreCreateMutex();
    command_ack = xSemaphoreCreateBinary();
    if (!command_lock || !command_ack) {
        goto fail;
    }
    const uart_config_t uart_config = {
        .baud_rate = 460800,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    /* 不安装普通 UART ring-buffer 驱动，避免与 UHCI 争用 RX FIFO。 */
    ESP_GOTO_ON_ERROR(uart_param_config(UART_NUM_1, &uart_config), fail, TAG, "UART config");
    ESP_GOTO_ON_ERROR(uart_set_pin(UART_NUM_1, PIN_ESP_TXD1, PIN_ESP_RXD1,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), fail, TAG, "UART pins");
    ESP_GOTO_ON_ERROR(uart_set_rx_timeout(UART_NUM_1, 4), fail, TAG, "UART idle timeout");
    const uhci_controller_config_t dma_config = {
        .uart_port = UART_NUM_1,
        .tx_trans_queue_depth = 1,
        .max_transmit_size = sizeof(tx_buffer),
        .max_receive_internal_mem = sizeof(rx_buffer),
        .dma_burst_size = 0,
        .max_packet_receive = RX_SIZE,
        .rx_eof_flags = {.idle_eof = 1, .length_eof = 1},
    };
    ESP_GOTO_ON_ERROR(uhci_new_controller(&dma_config, &controller), fail, TAG, "UHCI init");
    const uhci_event_callbacks_t callbacks = {.on_rx_trans_event = on_receive};
    ESP_GOTO_ON_ERROR(uhci_register_event_callbacks(controller, &callbacks, NULL), fail, TAG, "DMA callback");
    if (xTaskCreatePinnedToCore(receive_task, "sdm50_rx", 3072, NULL, 12,
                                &rx_task, xPortGetCoreID()) != pdPASS) {
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }
    waiting_since_us = esp_timer_get_time();
    ESP_GOTO_ON_ERROR(uhci_receive(controller, rx_buffer, sizeof(rx_buffer)), fail, TAG, "DMA receive");
    initialized = true;
    return ESP_OK;

fail:
    if (rx_task) {
        vTaskDelete(rx_task);
        rx_task = NULL;
    }
    if (controller) {
        uhci_del_controller(controller);
        controller = NULL;
    }
    if (command_ack) {
        vSemaphoreDelete(command_ack);
        command_ack = NULL;
    }
    if (command_lock) {
        vSemaphoreDelete(command_lock);
        command_lock = NULL;
    }
    return ret;
}

static esp_err_t command_support(range_link_t link, bool enabled)
{
    if (link == RANGE_LINK_INCOMPATIBLE) return ESP_ERR_INVALID_VERSION;
    if (link == RANGE_LINK_VIEWFINDER && !enabled) return ESP_ERR_NOT_SUPPORTED;
    return ESP_OK;
}

static esp_err_t send_command(bool enabled)
{
    /* 上次 TX 超时也不能覆盖仍由 DMA 持有的静态缓冲。 */
    esp_err_t result = uhci_wait_all_tx_transaction_done(controller, COMMAND_TIMEOUT_MS);
    if (result != ESP_OK) {
        return result;
    }
    xSemaphoreTake(command_ack, 0);
    const uint8_t mode = enabled ? 2 : 0;
    tx_buffer[0] = 0x5a;
    tx_buffer[1] = 0x0a;
    tx_buffer[2] = 2;
    tx_buffer[3] = mode;
    tx_buffer[4] = 0;
    tx_buffer[5] = (uint8_t)~(0x0a + 2 + mode);
    portENTER_CRITICAL(&sample_lock);
    expected_mode = mode;
    result = command_support(latest.link, enabled);
    pending_command = result == ESP_OK;
    portEXIT_CRITICAL(&sample_lock);
    if (result != ESP_OK) return result;
    result = uhci_transmit(controller, tx_buffer, 6);
    if (result == ESP_OK) {
        xSemaphoreTake(command_ack, pdMS_TO_TICKS(COMMAND_TIMEOUT_MS));
    }
    portENTER_CRITICAL(&sample_lock);
    if (result == ESP_OK) {
        result = pending_command ? ESP_ERR_TIMEOUT : command_support(latest.link, enabled);
    }
    pending_command = false;
    portEXIT_CRITICAL(&sample_lock);
    return result;
}

static esp_err_t set_measuring(bool enabled)
{
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(command_lock, pdMS_TO_TICKS(COMMAND_TIMEOUT_MS)) != pdTRUE)
        return ESP_ERR_TIMEOUT;

    esp_err_t result;
    for (unsigned attempt = 0; attempt < PROBE_ATTEMPTS; ++attempt) {
        result = send_command(enabled);
        if (result != ESP_ERR_TIMEOUT || !enabled) break;
        portENTER_CRITICAL(&sample_lock);
        const range_link_t link = latest.link;
        portEXIT_CRITICAL(&sample_lock);
        if (link != RANGE_LINK_UNKNOWN) break;
    }
    xSemaphoreGive(command_lock);
    return result;
}

esp_err_t sdm50_start(void)
{
    return set_measuring(true);
}

esp_err_t sdm50_stop(void)
{
    return set_measuring(false);
}

void sdm50_report_viewfinder(bool focus_valid, uint32_t distance_mm, bool infinity,
                             viewfinder_mode_t mode)
{
    if (!initialized || xSemaphoreTake(command_lock, 0) != pdTRUE) return;
    portENTER_CRITICAL(&sample_lock);
    const bool finder = latest.link == RANGE_LINK_VIEWFINDER;
    portEXIT_CRITICAL(&sample_lock);
    if (finder && uhci_wait_all_tx_transaction_done(controller, 0) == ESP_OK) {
        const uint32_t value = !focus_valid ? 0 : infinity ? UINT32_MAX : distance_mm;
        tx_buffer[0] = 0x55;
        tx_buffer[1] = 0xaa;
        tx_buffer[2] = FINDER_FOCUS;
        tx_buffer[3] = 4;
        uint8_t sum = FINDER_FOCUS + 4;
        for (unsigned i = 0; i < 4; ++i) {
            tx_buffer[4 + i] = (uint8_t)(value >> (8 * i));
            sum += tx_buffer[4 + i];
        }
        tx_buffer[8] = (uint8_t)~sum;

        /* Send two separately checksummed frames in one DMA transaction. */
        uint8_t *mode_frame = tx_buffer + FINDER_FOCUS_FRAME_SIZE;
        mode_frame[0] = 0x55;
        mode_frame[1] = 0xaa;
        mode_frame[2] = FINDER_DISPLAY_MODE;
        mode_frame[3] = 1;
        mode_frame[4] = (uint8_t)mode;
        mode_frame[5] = (uint8_t)~(FINDER_DISPLAY_MODE + 1 + mode_frame[4]);
        uhci_transmit(controller, tx_buffer, sizeof(tx_buffer));
    }
    xSemaphoreGive(command_lock);
}

esp_err_t sdm50_get_sample(sdm50_sample_t *sample)
{
    if (!sample) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&sample_lock);
    *sample = latest;
    const int64_t reference = sample->status == SDM50_WAITING
                            ? waiting_since_us : sample->timestamp_us;
    portEXIT_CRITICAL(&sample_lock);
    if ((sample->status == SDM50_WAITING || sample->status == SDM50_VALID ||
         sample->status == SDM50_NO_TARGET || sample->status == SDM50_TOO_CLOSE) &&
        esp_timer_get_time() - reference > STALE_US) {
        sample->status = SDM50_STALE;
    }
    return ESP_OK;
}
