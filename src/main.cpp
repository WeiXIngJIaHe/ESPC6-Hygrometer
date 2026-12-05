#include <Arduino.h>
#include "UC8253.h"
#include "AHT20.h"
#include <Wire.h>
#include "ICP20100.h"
#include <GUI.h>
#include "Font.h"
#include "const_time.h"

// ==================== 右侧面板布局坐标常量 (416x240) ====================
#define PANEL_X_START   192
#define PANEL_WIDTH     216

// 传感器三行基线与图标坐标
#define ICON_X          194
#define DATA_X_START    236
#define DATA_ERASE_X    234
#define DATA_ERASE_W    176

#define TEMP_ICON_Y     34
#define TEMP_BASE_Y     59

#define HUMI_ICON_Y     75
#define HUMI_BASE_Y     100

#define PRES_ICON_Y     116
#define PRES_BASE_Y     141

// 底部漫画立体阴影时钟卡片坐标
#define CLK_CARD_X      192
#define CLK_CARD_Y      157
#define CLK_CARD_W      212
#define CLK_CARD_H      71
#define CLK_BASE_Y      (CLK_CARD_Y + 52)

// 电池电压 ADC 采样引脚（设为 -1 表示当前为 USB 供电默认满电；若接入分压电路可改为 GPIO 0~5）
#define BAT_ADC_PIN     -1
#define BAT_DIVIDER_MUL 2.0f

struct SystemData
{
    float Temp;
    float Humi;
    float Pressure;
    bool ahtValid;
    bool icpValid;
    bool timeValid;
    int batteryStep; // 0, 25, 50, 75, 100
};

AHT20 aht;
ICP20100 icp;
EPD_UC8253 epd;
SystemData sysData = {25.0f, 50.0f, 101.3f, false, false, false, 100};
static bool hasIcpSensor = false;
static int lastFaceState = -1;

// 4x4 Bayer 有序网点矩阵（用于绘制漫画风 50% 网点卡片投影）
static const uint8_t BAYER4_UI[4][4] = {
    { 0,  8,  2, 10},
    {12,  4, 14,  6},
    { 3, 11,  1,  9},
    {15,  7, 13,  5}
};

// 判断当前温湿度是否处于舒适范围 (20~30°C 且 40%~60% RH)
inline int getComfortFaceState(const SystemData &data)
{
    return (data.Temp >= 20.0f && data.Temp <= 30.0f &&
            data.Humi >= 40.0f && data.Humi <= 60.0f) ? 1 : 0;
}

// 读取电池电量档位 (0 / 25 / 50 / 75 / 100)
int readBatteryStep()
{
#if (BAT_ADC_PIN >= 0)
    uint32_t mv = analogReadMilliVolts(BAT_ADC_PIN);
    float vbat = (mv * BAT_DIVIDER_MUL) / 1000.0f;
    if (vbat >= 4.00f) return 100;
    if (vbat >= 3.82f) return 75;
    if (vbat >= 3.68f) return 50;
    if (vbat >= 3.50f) return 25;
    return 0;
#else
    return 100; // USB 常电默认显示满电
#endif
}

const unsigned char* getBatteryBitmap(int step)
{
    if (step >= 100) return EM_100;
    if (step >= 75)  return EM_75;
    if (step >= 50)  return EM_50;
    if (step >= 25)  return EM_25;
    return EM_NOT;
}

// 绘制底部漫画风立体网点阴影时钟外框
void drawClockCardFrame()
{
    // 1. 绘制右下偏移 4px 的 50% Bayer 网点立体投影
    for (int16_t y = CLK_CARD_Y + 4; y < CLK_CARD_Y + CLK_CARD_H + 4; ++y)
    {
        for (int16_t x = CLK_CARD_X + 4; x < CLK_CARD_X + CLK_CARD_W + 4; ++x)
        {
            uint8_t color = (8 > BAYER4_UI[y & 3][x & 3]) ? 0 : 1;
            epd.drawPixel(x, y, color);
        }
    }

    // 2. 清空卡片主体为纯白背景
    epd.fillRect(CLK_CARD_X, CLK_CARD_Y, CLK_CARD_W, CLK_CARD_H, 1);

    // 3. 绘制 2px 切角粗黑边框
    epd.fillRect(CLK_CARD_X + 2, CLK_CARD_Y, CLK_CARD_W - 4, 2, 0);
    epd.fillRect(CLK_CARD_X + 2, CLK_CARD_Y + CLK_CARD_H - 2, CLK_CARD_W - 4, 2, 0);
    epd.fillRect(CLK_CARD_X, CLK_CARD_Y + 2, 2, CLK_CARD_H - 4, 0);
    epd.fillRect(CLK_CARD_X + CLK_CARD_W - 2, CLK_CARD_Y + 2, 2, CLK_CARD_H - 4, 0);
    epd.drawPixel(CLK_CARD_X + 1, CLK_CARD_Y + 1, 0);
    epd.drawPixel(CLK_CARD_X + CLK_CARD_W - 2, CLK_CARD_Y + 1, 0);
    epd.drawPixel(CLK_CARD_X + 1, CLK_CARD_Y + CLK_CARD_H - 2, 0);
    epd.drawPixel(CLK_CARD_X + CLK_CARD_W - 2, CLK_CARD_Y + CLK_CARD_H - 2, 0);

    // 4. 四角装饰铆钉点
    epd.fillRect(CLK_CARD_X + 5, CLK_CARD_Y + 5, 2, 2, 0);
    epd.fillRect(CLK_CARD_X + CLK_CARD_W - 7, CLK_CARD_Y + 5, 2, 2, 0);
    epd.fillRect(CLK_CARD_X + 5, CLK_CARD_Y + CLK_CARD_H - 7, 2, 2, 0);
    epd.fillRect(CLK_CARD_X + CLK_CARD_W - 7, CLK_CARD_Y + CLK_CARD_H - 7, 2, 2, 0);
}

// 在显存中渲染温湿度与大气压数值（不触发单独刷屏，便于开机首屏合并或局刷调用）
void renderSensorValuesToBuffer(const SystemData &data)
{
    // 仅擦除数值文字区，不触碰左侧图标与行间虚线分割线
    epd.fillRect(DATA_ERASE_X, TEMP_ICON_Y + 2, DATA_ERASE_W, 29, 1);
    epd.fillRect(DATA_ERASE_X, HUMI_ICON_Y + 2, DATA_ERASE_W, 29, 1);
    epd.fillRect(DATA_ERASE_X, PRES_ICON_Y + 2, DATA_ERASE_W, 29, 1);

    epd.setTextColor(0);
    epd.setTextSize(1);

    // 1. 温度 + °C 图片数组
    epd.setFont(&UI_Data_Font);
    epd.setCursor(DATA_X_START, TEMP_BASE_Y);
    epd.print(data.Temp, 1);
    int16_t celX = epd.getCursorX() + 2;
    epd.drawBitmap(celX, TEMP_BASE_Y + CELSIUS_Y_OFFSET, CELSIUS, CELSIUS_W, CELSIUS_H, 1, 0);

    // 2. 湿度 + %
    epd.setFont(&UI_Data_Font);
    epd.setCursor(DATA_X_START, HUMI_BASE_Y);
    epd.print(data.Humi, 1);
    epd.setCursor(epd.getCursorX() + 3, HUMI_BASE_Y);
    epd.print("%");

    // 3. 大气压 + kPa (若未检测到 ICP20100 则显示 "---.- kPa")
    epd.setFont(&UI_Data_Font);
    epd.setCursor(DATA_X_START, PRES_BASE_Y);
    if (data.icpValid)
    {
        epd.print(data.Pressure, 1);
    }
    else
    {
        epd.print("---.-");
    }
    int16_t kpaX = epd.getCursorX() + 4;
    epd.setFont(&UI_Small_Font);
    epd.setCursor(kpaX, PRES_BASE_Y);
    epd.print("kPa");
}

// 绘制完整静态框架与初始画面
void drawUserInterface()
{
    epd.clearBuffer();

    // 1. 左侧主人物表情 (184x240)
    lastFaceState = getComfortFaceState(sysData);
    const unsigned char *initMiku = (lastFaceState == 1) ? MIKU_HAPPY : MIKU_DIZZY;
    epd.drawBitmap(0, 0, initMiku, 184, 240, 1, 0);

    // 2. 顶部状态栏双层分割线 (y=26 实线 + y=28 点阵线)
    epd.fillRect(PANEL_X_START, 26, PANEL_WIDTH, 1, 0);
    for (int16_t x = PANEL_X_START; x < PANEL_X_START + PANEL_WIDTH; x += 2)
    {
        epd.drawPixel(x, 28, 0);
    }

    // 3. 传感器三枚手绘网点风图标 (太阳、水滴、气压表盘) 与行间虚线
    epd.drawBitmap(ICON_X, TEMP_ICON_Y, TEMP, ICON_SENSOR_W, ICON_SENSOR_H, 1, 0);
    for (int16_t x = DATA_X_START; x < 405; x += 4)
    {
        epd.drawPixel(x, 70, 0);
    }

    epd.drawBitmap(ICON_X, HUMI_ICON_Y, HUMI, ICON_SENSOR_W, ICON_SENSOR_H, 1, 0);
    for (int16_t x = DATA_X_START; x < 405; x += 4)
    {
        epd.drawPixel(x, 111, 0);
    }

    epd.drawBitmap(ICON_X, PRES_ICON_Y, PRESSURE, ICON_SENSOR_W, ICON_SENSOR_H, 1, 0);

    // 4. 底部漫画立体时钟卡片外框
    drawClockCardFrame();

    // 5. 写入初始传感器数值
    renderSensorValuesToBuffer(sysData);
}

void updateSensors(SystemData &data)
{
    float t_aht = 0.0f, h_aht = 0.0f;
    if (aht.readData(t_aht, h_aht))
    {
        data.Temp = t_aht;
        data.Humi = h_aht;
        data.ahtValid = true;
    }

    if (hasIcpSensor)
    {
        float p_kpa = 0.0f, t_icp = 0.0f;
        if (icp.getData(p_kpa, t_icp) && p_kpa > 30.0f && p_kpa < 130.0f)
        {
            data.Pressure = p_kpa;
            data.icpValid = true;
        }
    }

    data.batteryStep = readBatteryStep();
    data.timeValid = isTimeSynchronized();
}

// 更新顶部状态栏（日期/状态文本、WiFi 角标、电池电量角标）与底部卡片大时钟
void UPTime(bool forceRefresh = false, bool renderOnly = false)
{
    static int lastWifiState = -1;
    static int lastBatStep = -1;
    static String lastHeaderStr = "";
    bool needRefresh = false;

    // 1. 顶部左侧日期/网络状态文本
    String headerStr = getStatusHeaderString();
    if (forceRefresh || headerStr != lastHeaderStr)
    {
        lastHeaderStr = headerStr;
        epd.fillRect(PANEL_X_START, 4, 150, 20, 1);
        epd.setFont(&UI_Small_Font);
        epd.setTextSize(1);
        epd.setTextColor(0);
        epd.setCursor(194, 19);
        epd.print(headerStr);
        needRefresh = true;
    }

    // 2. 顶部右侧 Wi-Fi 角标 (24x18)
    int currentWifiState = (WiFi.status() == WL_CONNECTED) ? 1 : 0;
    if (forceRefresh || currentWifiState != lastWifiState)
    {
        lastWifiState = currentWifiState;
        epd.fillRect(348, 5, ICON_WIFI_W, ICON_WIFI_H, 1);
        epd.drawBitmap(348, 5, (currentWifiState == 1) ? WIFI : WIFI_NOT, ICON_WIFI_W, ICON_WIFI_H, 1, 0);
        needRefresh = true;
    }

    // 3. 顶部最右侧 电池电量角标 (28x16)
    int currentBatStep = sysData.batteryStep;
    if (forceRefresh || currentBatStep != lastBatStep)
    {
        lastBatStep = currentBatStep;
        epd.fillRect(378, 6, ICON_BAT_W, ICON_BAT_H, 1);
        epd.drawBitmap(378, 6, getBatteryBitmap(currentBatStep), ICON_BAT_W, ICON_BAT_H, 1, 0);
        needRefresh = true;
    }

    // 4. 底部卡片居中无锯齿大时钟
    String clockStr;
    if (checkClockChanged(clockStr, forceRefresh))
    {
        // 仅擦除卡片内部文字区，保留卡片边框、四角铆钉与网点阴影
        epd.fillRect(CLK_CARD_X + 8, CLK_CARD_Y + 8, CLK_CARD_W - 16, CLK_CARD_H - 16, 1);
        epd.setFont(&UI_Clock_Font);
        epd.setTextSize(1);
        epd.setTextColor(0);

        int16_t x1, y1;
        uint16_t tw, th;
        epd.getTextBounds(clockStr, 0, CLK_BASE_Y, &x1, &y1, &tw, &th);
        int16_t centeredX = CLK_CARD_X + ((int16_t)CLK_CARD_W - (int16_t)tw) / 2 - x1;
        epd.setCursor(centeredX, CLK_BASE_Y);
        epd.print(clockStr);
        needRefresh = true;
    }

    if (needRefresh && !renderOnly)
    {
        epd.initPartial();
        epd.display();
    }
}

void updateDataUI(const SystemData &data)
{
    renderSensorValuesToBuffer(data);
    epd.initPartial();
    epd.display();
}

void updrawface()
{
    int currentFaceState = getComfortFaceState(sysData);
    if (currentFaceState == lastFaceState)
    {
        return; // 舒适度状态未变化时不触发刷屏
    }
    lastFaceState = currentFaceState;

    epd.initPartial();
    const unsigned char *targetMiku = (currentFaceState == 1) ? MIKU_HAPPY : MIKU_DIZZY;
    epd.drawBitmap(0, 0, targetMiku, 184, 240, 1, 0);
    epd.display();
}

void setup()
{
    Serial.begin(115200);
    delay(1000);
    Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);

#if (BAT_ADC_PIN >= 0)
    pinMode(BAT_ADC_PIN, INPUT);
#endif

    if (!aht.begin())
    {
        Serial.println("[Sensor] AHT20 not found!");
    }

    hasIcpSensor = icp.begin(Wire);
    if (!hasIcpSensor)
    {
        Serial.println("[Sensor] ICP20100 not detected, pressure will show ---.- kPa");
    }

    // 启动后台 Wi-Fi 连接与 SNTP 自动授时
    setupTimeSystem(ssid, password);

    // 初始化墨水屏，短暂等待首次授时并读取传感器，将整屏内容合并为一次开机全刷输出
    epd.begin();
    sysData.timeValid = waitForInitialTimeSync(5000);
    updateSensors(sysData);
    drawUserInterface();
    UPTime(true, true);
    epd.display();
}

void loop()
{
    // 每秒非阻塞维护 Wi-Fi 重连，并实时响应整分跳变与 Wi-Fi/电量角标变化
    for (int i = 0; i < 10; ++i)
    {
        maintainWiFiAndTime();
        UPTime(false, false);
        delay(1000);
    }

    updateSensors(sysData);
    updateDataUI(sysData);
    updrawface();
}
