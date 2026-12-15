#ifndef GATEWAY_H
#define GATEWAY_H

#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "mqtt_client.h"
#include "can_client.h"
#include "uds_client.h"

// 方案 B: 主线程用 epoll 同时监听 CAN 响应 / MQTT 唤醒(eventfd) / P2 超时(timerfd)。
// MQTT 的接收在 Paho 回调线程里完成, 只做"入队 + 写 eventfd", 不阻塞。
class Gateway {
public:
    Gateway();
    ~Gateway();

    bool start(const Config& config);   // 阻塞式事件循环, Ctrl+C 退出
    void stop();

private:
    struct Pending {
        std::vector<uint8_t> bytes;
        std::string          responseTopic;
        std::chrono::steady_clock::time_point sendTime;
    };

    void onMqttMessage(const std::string& topic, const std::string& payload);
    void pump();          // 处理 MQTT 队列 + 尝试把队头 UDS 请求发上 CAN
    void readCan();       // 非阻塞读 CAN 响应 -> 回传 MQTT -> 继续发下一条
    void checkTimeout();  // timerfd 驱动 P2 超时
    void drainEventFd();
    void drainTimerFd();
    bool inFlightIdle() const { return inflight_.bytes.empty(); }

    Config      cfg_;
    MqttClient  mqtt_;
    CanClient   can_;

    int  epollFd_ = -1;
    int  eventFd_ = -1;
    int  timerFd_ = -1;
    bool running_ = false;

    std::mutex mtx_;
    std::deque<std::pair<std::string, std::string>> mqttQueue_;  // topic, payload

    std::deque<Pending> pending_;    // 等待发送的 UDS 请求
    Pending             inflight_;   // 当前在途(一次 ISO-TP 连接只允许一条)
};

#endif
