#ifndef CONST_TIME_H
#define CONST_TIME_H

#include <Arduino.h>
#include <WiFi.h>
#include "time.h"
#include "esp_sntp.h"

// ==================== Wi-Fi 与 NTP 配置 ====================
const char* ssid       = "JiaHe";            // 2.4GHz Wi-Fi 名称
const char* password   = "12345678";         // Wi-Fi 密码

// 优先使用国内低延迟 NTP 服务器，保留全球标准池作为兜底
const char* ntpServer1 = "ntp.aliyun.com";   // 首选：阿里云 NTP
const char* ntpServer2 = "ntp.tencent.com";  // 备选：腾讯云 NTP
const char* ntpServer3 = "pool.ntp.org";     // 兜底：国际标准 NTP 池

// POSIX 时区字符串：东八区 (UTC+8，POSIX 规范中负号代表快于 UTC)
const char* timeZone   = "CST-8";

// 断线自动重连间隔（毫秒），避免在事件回调中阻塞系统任务
static const unsigned long WIFI_RECONNECT_INTERVAL_MS = 5000;
// SNTP 后台自动校准周期（1 小时）
static const uint32_t SNTP_SYNC_INTERVAL_MS = 3600000UL;

// ==================== 运行状态变量 ====================
static struct tm timeinfo;
static volatile bool isTimeSynced       = false;
static volatile bool wifiNeedReconnect  = false;
static volatile bool wifiApNotFound     = false;
static unsigned long lastReconnectAttemptMs = 0;

// SNTP 时间同步完成回调
inline void timeSyncCallback(struct timeval *tv) {
    isTimeSynced = true;
    struct tm syncedTm;
    time_t now = tv ? tv->tv_sec : time(nullptr);
    localtime_r(&now, &syncedTm);
    Serial.printf("[SNTP] 时间同步成功: %04d-%02d-%02d %02d:%02d:%02d (UTC+8)\n",
                  syncedTm.tm_year + 1900, syncedTm.tm_mon + 1, syncedTm.tm_mday,
                  syncedTm.tm_hour, syncedTm.tm_min, syncedTm.tm_sec);
}

// 启动或重启 SNTP 授时服务（在获取到 IP 与 DNS 后调用，避免首次 DNS 解析失败进入退避）
inline void startSntpSync() {
    esp_sntp_set_time_sync_notification_cb(timeSyncCallback);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_IMMED);
    esp_sntp_set_sync_interval(SNTP_SYNC_INTERVAL_MS);
    configTzTime(timeZone, ntpServer1, ntpServer2, ntpServer3);
    Serial.println("[SNTP] 已发起 NTP 网络授时请求...");
}

// Wi-Fi 异步事件回调（严禁在此处调用 delay 阻塞系统事件队列）
inline void WiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
    switch (event) {
        case ARDUINO_EVENT_WIFI_STA_START:
            Serial.println("[WiFi] Station 模式已启动，正在连接热点...");
            break;

        case ARDUINO_EVENT_WIFI_STA_CONNECTED:
            Serial.println("[WiFi] 已关联 AP，正在通过 DHCP 获取 IP...");
            wifiNeedReconnect = false;
            wifiApNotFound = false;
            break;

        case ARDUINO_EVENT_WIFI_STA_GOT_IP:
            Serial.print("[WiFi] 已连接! IP 地址: ");
            Serial.print(WiFi.localIP());
            Serial.printf(" | 信号强度: %d dBm\n", WiFi.RSSI());
            wifiNeedReconnect = false;
            wifiApNotFound = false;
            // 网络就绪后立即启动 SNTP 同步时间
            startSntpSync();
            break;

        case ARDUINO_EVENT_WIFI_STA_DISCONNECTED: {
            uint8_t reason = info.wifi_sta_disconnected.reason;
            Serial.printf("[WiFi] 连接断开，原因码: [%u] ", reason);

            if (reason == 202 || reason == 15) {
                Serial.println("-> 密码错误 (AUTH_FAIL)");
            } else if (reason == 201) {
                Serial.println("-> 找不到热点，请检查名称及是否为 2.4GHz 频段 (NO_AP_FOUND)");
                wifiApNotFound = true;
            } else if (reason == 2) {
                Serial.println("-> 认证过期 (AUTH_EXPIRE)");
            } else {
                Serial.println("-> 链路中断，稍后自动重连");
            }

            wifiNeedReconnect = true;
            lastReconnectAttemptMs = millis();
            break;
        }

        default:
            break;
    }
}

// 初始化 Wi-Fi 与时间同步系统
inline void setupTimeSystem(const char* targetSsid, const char* targetPwd) {
    // 先预设本地时区，保证任何时刻调用 localtime_r 时区一致
    setenv("TZ", timeZone, 1);
    tzset();

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.onEvent(WiFiEvent);

    Serial.printf("[WiFi] 开始连接热点: %s\n", targetSsid);
    WiFi.begin(targetSsid, targetPwd);
    // 关闭 Wi-Fi 调制解调器休眠，提高 ESP32-C6 接收 UDP NTP 报文的响应速度与稳定性
    WiFi.setSleep(false);
}

// 在主循环中调用的非阻塞 Wi-Fi 守护函数（负责断线后的定时重连）
inline void maintainWiFiAndTime() {
    if (WiFi.status() != WL_CONNECTED && wifiNeedReconnect) {
        unsigned long now = millis();
        if (now - lastReconnectAttemptMs >= WIFI_RECONNECT_INTERVAL_MS) {
            lastReconnectAttemptMs = now;
            Serial.println("[WiFi] 正在尝试重新连接...");
            WiFi.disconnect(false, false);
            WiFi.begin(ssid, password);
        }
    }
}

// 非阻塞快速读取系统本地时间（避免默认 getLocalTime 未同步时阻塞 5000ms）
inline bool getLocalTimeFast(struct tm *info) {
    return getLocalTime(info, 0);
}

// 判断系统时间是否已完成有效同步
inline bool isTimeSynchronized() {
    if (isTimeSynced) {
        return true;
    }
    struct tm tmp;
    if (getLocalTimeFast(&tmp)) {
        isTimeSynced = true;
        return true;
    }
    return false;
}

// 开机首次等待时间同步（带超时保护，找不到热点时提前退出，避免无网环境卡开机界面）
inline bool waitForInitialTimeSync(uint32_t timeoutMs = 6000) {
    unsigned long startMs = millis();
    while (millis() - startMs < timeoutMs) {
        if (isTimeSynchronized()) {
            return true;
        }
        if (wifiApNotFound) {
            Serial.println("[SNTP] 当前未发现目标热点，跳过开机等待，进入后台重连模式");
            break;
        }
        maintainWiFiAndTime();
        delay(100);
    }
    return isTimeSynchronized();
}

// 获取顶部状态栏日期/网络状态文本（如 "11/30 MON"、"SYNCING.." 或 "NO WIFI"）
inline String getStatusHeaderString() {
    static const char* WEEKDAYS[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    if (getLocalTimeFast(&timeinfo)) {
        char buf[16];
        int wday = (timeinfo.tm_wday >= 0 && timeinfo.tm_wday <= 6) ? timeinfo.tm_wday : 0;
        snprintf(buf, sizeof(buf), "%02d/%02d %s", timeinfo.tm_mon + 1, timeinfo.tm_mday, WEEKDAYS[wday]);
        return String(buf);
    }
    if (WiFi.status() == WL_CONNECTED) {
        return "SYNCING..";
    }
    return "NO WIFI";
}

// 获取当前格式化时钟字符串（未同步时返回 "--:--"）
inline String getClockString() {
    if (!getLocalTimeFast(&timeinfo)) {
        return "--:--";
    }
    char timeStr[8];
    snprintf(timeStr, sizeof(timeStr), "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
    return String(timeStr);
}

// 检查时钟显示内容是否发生变化（涵盖：开机首次绘制 "--:--"、首次同步成功跳变、以及每分钟整点变化）
inline bool checkClockChanged(String &outClockStr, bool forceUpdate = false) {
    static String lastClockStr = "";
    outClockStr = getClockString();
    if (forceUpdate || outClockStr != lastClockStr) {
        lastClockStr = outClockStr;
        return true;
    }
    return false;
}

// 兼容原有接口：检查分钟是否变化
inline bool checkMinuteChanged() {
    String dummy;
    return checkClockChanged(dummy, false);
}

#endif // CONST_TIME_H
