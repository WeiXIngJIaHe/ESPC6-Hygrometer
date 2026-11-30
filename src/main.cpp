#include <Arduino.h>
#include "UC8253.h"
#include "AHT20.h"
#include <Wire.h>
#include "ICP20100.h"
#include <GUI.h>
#include "Font.h"
#include "const_time.h"

#define DATA_X_START 250
#define TEMP_Y       50
#define HUMI_Y       120
#define pressure_Y   220
#define ERASE_W      120  // 擦除宽度 (足够覆盖数字即可)
#define ERASE_H      60   // 擦除高度 (对应 TextSize 2 的高度)

struct SystemData // 结构体初始化
{
    float Temp;
    float Humi;
    float Pressure;
    bool timeValid;
};

// 实例化传感器与墨水屏对象
AHT20 aht;
ICP20100 icp;
EPD_UC8253 epd;
SystemData sysData = {0.0f, 0.0f, 0.0f, false};

void drawUserInterface()
{
    epd.clearBuffer();                               // 清空缓存
    epd.drawBitmap(200, 14, TEMP, 48, 50, 1, 0);     // 绘制温度图标
    epd.drawBitmap(210, 80, HUMI, 30, 54, 1, 0);     // 绘制湿度图标
    epd.drawBitmap(0, 0, Background, 184, 240, 1, 0);// 绘制背景图片

    epd.setFont(&Rajdhani_Light_612pt7b);
    epd.setTextSize(1);
    epd.setTextColor(0);                             // 黑色字
    epd.setCursor(245, 230);                         // 预留气压位置
    /*epd.print("200");
    epd.print("KPa");*/
}

void updateSensors(SystemData &data)
{
    // 读取 AHT20 温湿度
    float t_aht = 0.0f, h_aht = 0.0f;
    if (aht.readData(t_aht, h_aht))
    {
        data.Temp = t_aht;
        data.Humi = h_aht;
    }
    data.timeValid = isTimeSynchronized();
}

void UPTime(bool forceRefresh = false)
{
    static int lastWifiState = -1; // -1: 未初始化, 0: 未连接, 1: 已连接
    bool needRefresh = false;

    // 1. 检查时间是否变化（包括开机显示 "--:--"、联网同步跳变、每分钟更新）
    String clockStr;
    if (checkClockChanged(clockStr, forceRefresh))
    {
        epd.fillRect(220, 145, 150, 60, 1); // 擦除旧时间区域
        epd.setFont(&Rajdhani_Light_618pt7b);
        epd.setTextColor(0);                // 黑色字
        epd.setTextSize(2);
        epd.setCursor(220, 190);
        epd.print(clockStr);
        needRefresh = true;
    }

    // 2. 检查 Wi-Fi 状态图标是否变化（仅在状态改变或强制刷新时重绘，避免擦除不全与重复刷屏）
    int currentWifiState = (WiFi.status() == WL_CONNECTED) ? 1 : 0;
    if (forceRefresh || currentWifiState != lastWifiState)
    {
        lastWifiState = currentWifiState;
        epd.fillRect(370, 220, 20, 22, 1);  // 完整擦除旧图标区域，防止图标叠影
        if (currentWifiState == 1)
        {
            epd.drawBitmap(370, 220, WIFI, 20, 20, 1, 0);
        }
        else
        {
            epd.drawBitmap(370, 220, WIFI_NOT, 20, 20, 1, 0);
        }
        needRefresh = true;
    }

    // 3. 合并执行一次局部刷新，防止多次 display() 导致局刷 LUT 配置失效与多余闪烁
    if (needRefresh)
    {
        epd.initPartial();
        epd.display();
    }
}

void updateDataUI(const SystemData &data)
{
    epd.initPartial(); // 初始化局部刷新模式

    // 擦除旧温湿度数据
    epd.fillRect(DATA_X_START, TEMP_Y - 25, ERASE_W, ERASE_H, 1);
    epd.fillRect(DATA_X_START, HUMI_Y - 25, ERASE_W, 40, 1);

    // 写入新数据
    epd.setTextColor(0); // 黑色字
    epd.setTextSize(1);
    epd.setFont(&Rajdhani_Light_618pt7b);

    // 打印温度（开尔文 K）
    epd.setCursor(DATA_X_START, TEMP_Y);
    epd.print(data.Temp + 273.15);
    epd.print("K");

    // 打印湿度（%）
    epd.setCursor(DATA_X_START, HUMI_Y);
    epd.print(data.Humi);
    epd.print("%");
    epd.display(); // 局部刷新显示
}

void updrawface()
{
    static int lastFaceState = -1; // -1: 未初始化, 0: 睁眼, 1: 闭眼(舒适)
    int currentFaceState = (sysData.Temp >= 20 && sysData.Temp <= 30 &&
                            sysData.Humi >= 40 && sysData.Humi <= 60) ? 1 : 0;

    if (currentFaceState == lastFaceState)
    {
        return; // 表情未变化时不重复刷屏
    }
    lastFaceState = currentFaceState;

    epd.initPartial();
    epd.fillRect(83, 69, 20, 17, 1);
    if (currentFaceState == 1)
    {
        epd.drawBitmap(83, 69, EYE_Close, 20, 17, 1, 0);
    }
    else
    {
        epd.drawBitmap(83, 69, EYE_OPEN, 20, 17, 1, 0);
    }+
    epd.display();
}

void setup()
{
    Serial.begin(115200); // 启动串口调试
    delay(1000);          // 等待串口稳定
    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);

    // 检查温湿度传感器
    if (!aht.begin())
    {
        Serial.println("AHT20 not found!");
    }

    // 先启动后台 Wi-Fi 连接，利用墨水屏开机全刷时间并行完成联网与 DHCP
    setupTimeSystem(ssid, password);

    // 初始化墨水屏并执行开机全刷背景
    epd.begin();
    epd.clearBuffer();
    epd.fillScreen(1);
    drawUserInterface();
    epd.display();

    // 读取并刷新首次传感器数据与表情
    updateSensors(sysData);
    updateDataUI(sysData);
    updrawface();

    // 等待首次 NTP 授时完成（最多等待 6 秒；若无网络则立即绘制 "--:--" 并转入后台自动重连）
    sysData.timeValid = waitForInitialTimeSync(6000);
    UPTime(true);
}

void loop()
{
    // 每秒检测一次 Wi-Fi 重连、联网状态变化与整分跳变（无变化时 0 刷屏开销），每 10 秒采集刷新温湿度
    for (int i = 0; i < 10; ++i)
    {
        maintainWiFiAndTime();
        UPTime(false);
        delay(1000);
    }

    updateSensors(sysData);
    updateDataUI(sysData);
    updrawface();
}
