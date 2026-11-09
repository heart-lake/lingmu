# WebRTC 信令协议

本文定义 browser、video、tracker 经 server 交换信令的消息，不包含 WebRTC 视频或 DataChannel 业务数据。

## 连接与身份登记

客户端连接 server 的 `/signaling` WebSocket 路径，使用 JSON 对象传递消息。身份为 `browser`、`video` 或 `tracker`，每种身份最多同时登记一个连接。

连接后先发送登记消息：

```json
{
  "type": "register",
  "role": "browser"
}
```

server 登记成功后向该连接回复：

```json
{
  "type": "registered",
  "role": "browser"
}
```

客户端收到登记成功的回复后才能发送信令。重复登记、身份已被占用或身份无效时返回错误；连接断开后释放该身份，重新连接时需要重新登记。

## 信令转发

发送方提交以下消息，server 将其转发给 `dest` 对应的已登记连接：

```json
{
  "type": "signal",
  "src": "video",
  "dest": "browser",
  "payload": {
    "type": "offer",
    "sdp": "由 WebRTC 实现生成的 SDP 文本"
  }
}
```

上例中的 SDP 文本为示意占位内容。

| 字段 | 含义 |
| --- | --- |
| `type` | 固定为 `signal`。 |
| `src` | 发送方身份，必须与当前连接已登记的身份一致。 |
| `dest` | 接收方身份，取值为 `browser`、`video` 或 `tracker`。 |
| `payload` | 必填的 JSON 值，承载 SDP、ICE 候选等内容。server 不解释其内部结构。 |

接收方收到同样的 `type`、`src`、`dest` 和 `payload` 字段；回复时交换发送方和接收方身份。server 不单独发送转发成功的确认。目标未连接或发送失败时向发送方返回错误，不保存或重放信令。

## 通用协商时序

客户端 A、B 代表参与同一条 PeerConnection 的两个已登记身份。通用主流程如下：

```mermaid
sequenceDiagram
    autonumber
    participant A as 客户端 A
    participant S as Server
    participant B as 客户端 B

    A->>S: register(role=A)
    S-->>A: registered(role=A)
    B->>S: register(role=B)
    S-->>B: registered(role=B)

    A->>S: signal(src=A, dest=B, payload.type=offer)
    S->>B: signal(src=A, dest=B, payload.type=offer)
    B->>S: signal(src=B, dest=A, payload.type=answer)
    S->>A: signal(src=B, dest=A, payload.type=answer)

    Note over A,B: 双方应用 SDP 并完成 ICE/DTLS 后，PeerConnection 进入 connected。
```

上图只展示协议的通用主流程，省略请求触发、错误处理、重连和单独的 ICE 候选交换等分支。

## 视频预览协商

browser 登记成功后可向 video 发送以下 `payload`，请求开始视频连接协商：

```json
{"type": "request"}
```

video 返回的 `payload` 为：

```json
{"type": "offer", "sdp": "包含已收集 ICE 候选的完整 SDP 文本"}
```

`request` 不携带 SDP；`offer.sdp` 必须为非空字符串，声明 video 向 browser 发送 H.264 视频，并在本地 ICE 候选收集完成后发送。当前采用局域网内直连候选，不依赖外部 STUN/TURN。同一次人工联调中只发起一次预览请求；重新发起时按 [系统设计的人工恢复流程](../系统设计与实施计划.md#33-远程控制与状态) 清理旧连接。

video 在进入采集、编码和推流循环前等待本次连接建立；初始协商失败或 video 收到停止信号时不开始采集。

browser 接受 offer 后，向 video 返回以下 `payload`：

```json
{"type": "answer", "sdp": "包含已收集 ICE 候选的完整 SDP 回答文本"}
```

`answer.sdp` 必须为非空字符串，回应当前的 offer，并在 browser 本地 ICE 候选收集完成后发送；对应信令的 `src` 为 `browser`，`dest` 为 `video`。每次协商只应用一份 answer，不用 answer 发起新的协商。双方将收到的 SDP 设为远端描述后，继续进行 ICE 连通性检查和安全握手；收到或成功设置 SDP 本身不代表连接已建立，以各端 PeerConnection 的 `connected` 状态为准。

## 错误回复

server 将错误回复给提交该消息的连接：

```json
{
  "type": "error",
  "message": "目标未连接：video"
}
```

错误包括 JSON 或消息格式不合法、消息类型不支持、未登记、来源与登记身份不一致、目标无效或未连接，以及发送失败。`message` 为可显示的错误说明。
