#pragma once

#include <string>
#include <variant>

namespace lingmu::video {

// video 端自定义信令的消息格式；不管理连接状态，也不解析 SDP 内部内容。
class SignalingProtocolParser {
public:
    struct Registered {};
    struct ServerError {
        std::string message;
    };
    struct PreviewRequest {};
    struct Answer {
        std::string sdp;
    };
    struct UnsupportedSignal {
        std::string type;
    };

    using Message = std::variant<Registered, ServerError, PreviewRequest, Answer, UnsupportedSignal>;

    Message parse(const std::string& text) const;
    std::string make_registration() const;
    std::string make_offer(const std::string& sdp) const;
};

}  // namespace lingmu::video
