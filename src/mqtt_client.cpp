#include "mqtt_client.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

class MqttClient::Callback : public virtual mqtt::callback {
public:
    MsgHandler handler;
    std::function<void(const std::string&)> lostHandler;

    void connection_lost(const std::string& cause) override {
        std::cout << "[mqtt] connection lost: " << cause << std::endl;
        if (lostHandler) lostHandler(cause);
    }
    void message_arrived(mqtt::const_message_ptr msg) override {
        if (handler) handler(msg->get_topic(), msg->to_string());
    }
    void delivery_complete(mqtt::delivery_token_ptr) override {}
};

MqttClient::MqttClient() : callback_(std::make_unique<Callback>()) {}

MqttClient::~MqttClient() { disconnect(); }

void MqttClient::setMessageHandler(MqttClient::MsgHandler h) {
    callback_->handler = std::move(h);
}

void MqttClient::setStateHandler(MqttClient::StateHandler h) {
    stateHandler_ = std::move(h);
}

bool MqttClient::connect(const std::string& server, const std::string& clientId,
                         const std::string& statusTopic,
                         std::function<bool()> shouldStop,
                         int baseDelayMs, int maxDelayMs,
                         int totalTimeoutMs) {
    if (client_ && client_->is_connected()) return true;

    statusTopic_ = statusTopic;

    const auto begin = std::chrono::steady_clock::now();
    auto elapsedMs = [&]() -> long long {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - begin).count();
    };

    int attempt = 0;
    int delayMs = baseDelayMs;

    while (true) {
        if (shouldStop && shouldStop()) {
            std::cerr << "[mqtt] connect aborted by stop flag" << std::endl;
            return false;
        }
        if (totalTimeoutMs > 0 && elapsedMs() >= totalTimeoutMs) {
            std::cerr << "[mqtt] initial connect timed out after "
                      << elapsedMs() << "ms (" << attempt << " attempts)"
                      << std::endl;
            return false;
        }

        ++attempt;

        client_.reset(new mqtt::async_client(server, clientId));
        client_->set_callback(*callback_);

        callback_->lostHandler = [this](const std::string& cause) {
            connected_.store(false);
            if (stateHandler_) stateHandler_(false, cause);
        };

        client_->set_connected_handler([this](const std::string& cause) {
            connected_.store(true);
            std::cout << "[mqtt] connected/reconnected: " << cause << std::endl;

            for (const auto& kv : subscriptions_) {
                try {
                    client_->subscribe(kv.first, kv.second);
                } catch (const mqtt::exception& e) {
                    std::cerr << "[mqtt] re-subscribe failed " << kv.first
                              << ": " << e.what() << std::endl;
                }
            }
            if (!statusTopic_.empty())
                publish(statusTopic_, R"({"status":"online"})", 1, true);

            if (stateHandler_) stateHandler_(true, cause);
        });

        try {
            mqtt::connect_options opts;
            opts.set_keep_alive_interval(20);
            opts.set_clean_session(true);
            opts.set_automatic_reconnect(3, 30);

            if (!statusTopic_.empty()) {
                mqtt::will_options will(
                    statusTopic_,
                    std::string(R"({"status":"offline"})"),
                    1,
                    true);
                opts.set_will(will);
            }

            client_->connect(opts)->wait();
            connected_.store(true);
            if (attempt > 1)
                std::cout << "[mqtt] connected after " << attempt
                          << " attempts, elapsed " << elapsedMs() << "ms" << std::endl;
            return true;
        } catch (const mqtt::exception& e) {
            std::cerr << "[mqtt] initial connect failed (attempt " << attempt
                      << "): " << e.what()
                      << ", retry in " << delayMs << "ms" << std::endl;

            // 失败后立刻销毁，避免退避期间 automatic_reconnect 偷偷连上
            client_.reset();
            connected_.store(false);
        }

        // 计算本次 sleep 时间：不能超过剩余总超时
        int sleepMs = delayMs;
        if (totalTimeoutMs > 0) {
            long long remain = totalTimeoutMs - elapsedMs();
            if (remain <= 0) {
                std::cerr << "[mqtt] initial connect timed out after "
                          << elapsedMs() << "ms (" << attempt << " attempts)"
                          << std::endl;
                return false;
            }
            if (sleepMs > remain) sleepMs = static_cast<int>(remain);
        }

        // 可中断 sleep + 总超时检查
        int slept = 0;
        while (slept < sleepMs) {
            if (shouldStop && shouldStop()) return false;
            if (totalTimeoutMs > 0 && elapsedMs() >= totalTimeoutMs) {
                std::cerr << "[mqtt] initial connect timed out after "
                          << elapsedMs() << "ms (" << attempt << " attempts)"
                          << std::endl;
                return false;
            }
            int step = std::min(200, sleepMs - slept);
            std::this_thread::sleep_for(std::chrono::milliseconds(step));
            slept += step;
        }

        // 指数退避 + jitter
        delayMs = std::min(delayMs * 2, maxDelayMs);
        int jitter = std::rand() % (delayMs / 2 + 1);
        delayMs = std::min(maxDelayMs, delayMs + jitter);
    }
}

bool MqttClient::subscribe(const std::string& topic, int qos) {
    bool found = false;
    for (auto& kv : subscriptions_) {
        if (kv.first == topic) { kv.second = qos; found = true; break; }
    }
    if (!found) subscriptions_.emplace_back(topic, qos);

    if (!isConnected()) return true;

    try {
        client_->subscribe(topic, qos)->wait();
        return true;
    } catch (const mqtt::exception& e) {
        std::cerr << "[mqtt] subscribe failed: " << e.what() << std::endl;
        return false;
    }
}

bool MqttClient::publish(const std::string& topic, const std::string& payload,
                         int qos, bool retained, int waitMs) {
    if (!client_) return false;
    try {
        auto tok = client_->publish(topic, payload.data(), payload.size(), qos, retained);
        if (waitMs > 0 && tok)
            tok->wait_for(std::chrono::milliseconds(waitMs));
        return true;
    } catch (const mqtt::exception& e) {
        std::cerr << "[mqtt] publish failed: " << e.what() << std::endl;
        return false;
    }
}

void MqttClient::disconnect() {
    connected_.store(false);
    if (!client_) return;
    try {
        if (client_->is_connected())
            client_->disconnect()->wait();
    } catch (const mqtt::exception&) {}
}