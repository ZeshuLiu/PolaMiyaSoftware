#ifndef PM_SDM50_H
#define PM_SDM50_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    SDM50_WAITING,
    SDM50_VALID,
    SDM50_NO_TARGET,
    SDM50_STALE,
    SDM50_STOPPED,
    SDM50_RX_ERROR,
    SDM50_TOO_CLOSE,           /* 合法帧中的距离小于 50 mm。 */
} sdm50_status_t;

typedef enum {
    RANGE_LINK_UNKNOWN,
    RANGE_LINK_SDM50,
    RANGE_LINK_VIEWFINDER,
    RANGE_LINK_INCOMPATIBLE,
} range_link_t;

typedef enum {
    VIEWFINDER_MODE_SETTINGS = 0,
    VIEWFINDER_MODE_FOCUS = 1,
    VIEWFINDER_MODE_EJECT = 2,
    VIEWFINDER_MODE_INFO = 3,
} viewfinder_mode_t;

typedef struct {
    uint16_t distance_mm;       /* 仅 status == SDM50_VALID 时用于对焦。 */
    sdm50_status_t status;
    int64_t timestamp_us;        /* 最近一次合法测距帧的时间。 */
    uint32_t sequence;           /* 合法测距帧计数，包含无目标帧。 */
    uint32_t checksum_errors;
    uint32_t rx_errors;
    range_link_t link;
    uint8_t finder_version;     /* 取景器识别应答中的实际版本。 */
} sdm50_sample_t;

/* 开机调用一次；独占 UART1/UHCI。初始化成功不代表模块已响应。 */
esp_err_t sdm50_init(void);
/* 任务上下文。未识别设备时最多探测三次，取景器版本不兼容返回 ESP_ERR_INVALID_VERSION。 */
esp_err_t sdm50_start(void);
/* 直连时发送停止命令。取景器协议 v1 返回 ESP_ERR_NOT_SUPPORTED。 */
esp_err_t sdm50_stop(void);
/* 任务上下文读取一致快照；100 ms 无新测距帧则返回 STALE。 */
esp_err_t sdm50_get_sample(sdm50_sample_t *sample);
/* UI 周期调用，向已识别的取景器发布实际对焦距离和显示模式，发送忙时跳过。 */
void sdm50_report_viewfinder(bool focus_valid, uint32_t distance_mm, bool infinity,
                             viewfinder_mode_t mode);

#endif
