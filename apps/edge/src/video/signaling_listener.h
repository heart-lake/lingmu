#pragma once

#include "peer_connection.h"
#include "signaling_server.h"

namespace lingmu::video {

// 声明顺序为 server、peer、listener，保证回调引用的对象最后释放。
// request/answer 在信令事件线程执行，offer 完成后投递回该线程发送。
class SignalingListener final : public common::SignalingServer::Listener {
public:
    SignalingListener(common::SignalingServer& server, PeerConnection& peer)
        : server_(server), peer_(peer) {
        peer_.set_offer_handler([&server](const std::string& sdp) {
            server.post([&server, sdp] { server.send_offer(sdp); });
        });
        server_.register_listener(*this);
    }

    ~SignalingListener() override { server_.unregister_listener(*this); }
    SignalingListener(const SignalingListener&) = delete;
    SignalingListener& operator=(const SignalingListener&) = delete;

    void on_signaling_request() override { peer_.start_offer(); }
    void on_signaling_answer(const std::string& sdp) override {
        peer_.apply_answer(sdp);
    }

private:
    common::SignalingServer& server_;
    PeerConnection& peer_;
};

}  // namespace lingmu::video
