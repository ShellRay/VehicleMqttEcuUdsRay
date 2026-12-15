#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

#include <functional>
#include <memory>
#include <string>

#include "mqtt/async_client.h"

// Paho 回调只入队 + eventfd 唤醒, 不做阻塞操作, 把 MQTT 事件安全交给主线程 epoll。
class MqttClient {
public:
    using MsgHandler = std::function<void(const std::string& topic,
                                          const std::string& payload)>;

    MqttClient();
    ~MqttClient();

    void setMessageHandler(MsgHandler h);
    bool connect(const std::string& server, const std::string& clientId);
    bool subscribe(const std::string& topic, int qos);
    bool publish(const std::string& topic, const std::string& payload, int qos = 1, bool retained = false);
    void disconnect();

private:
    class Callback;
    std::unique_ptr<mqtt::async_client> client_;
    // Callback* callback_ = nullptr;//裸指针需要析构释放
    std::unique_ptr<Callback> callback_;//本身已经是指针语义了——它就是"一个独占拥有 Callback 的智能指针"
};

#endif
