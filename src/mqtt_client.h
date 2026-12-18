#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "mqtt/async_client.h"

class MqttClient {
public:
    using MsgHandler   = std::function<void(const std::string& topic,
                                            const std::string& payload)>;
    using StateHandler = std::function<void(bool connected, const std::string& cause)>;

    MqttClient();
    ~MqttClient();

    void setMessageHandler(MsgHandler h);
    void setStateHandler(StateHandler h);

    // 初始连接失败时按指数退避重试：
    //   shouldStop 返回 true 时立即中断退出（用于 Ctrl+C）
    //   baseDelayMs 首次重试延迟，maxDelayMs 单次退避上限
    //   totalTimeoutMs 初始连接总重试超时，<=0 表示无限重试
    bool connect(const std::string& server, const std::string& clientId,
                 const std::string& statusTopic = "",
                 std::function<bool()> shouldStop = nullptr,
                 int baseDelayMs = 1000,
                 int maxDelayMs = 30000,
                 int totalTimeoutMs = 30000);

    bool subscribe(const std::string& topic, int qos);

    // waitMs > 0 时阻塞等待发布确认；waitMs == 0 时 fire-and-forget
    bool publish(const std::string& topic, const std::string& payload,
                 int qos = 1, bool retained = false, int waitMs = 0);

    void disconnect();

    bool isConnected() const { return connected_.load(); }

private:
    class Callback;
    std::unique_ptr<mqtt::async_client> client_;
    std::unique_ptr<Callback>           callback_;

    std::string                              statusTopic_;
    std::vector<std::pair<std::string, int>> subscriptions_;
    std::atomic<bool>                        connected_{false};
    StateHandler                             stateHandler_;
};

#endif