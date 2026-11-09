# WebRTC 信令协议

本文定义 browser、video、tracker 经 server 交换信令的消息，不包含 WebRTC 视频或 DataChannel 业务数据。

## peer connection 建立总体时序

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

    A->>S: signal(src=A, dest=B, payload.type=request)
    S->>B: signal(src=A, dest=B, payload.type=request)
    B->>S: signal(src=B, dest=A, payload.type=offer)
    S->>A: signal(src=B, dest=A, payload.type=offer)
    A->>S: signal(src=A, dest=B, payload.type=answer)
    S->>B: signal(src=A, dest=B, payload.type=answer)

    Note over A,B: 双方应用 SDP 后，PeerConnection 进入 connected。
```

## 客户端连接服务器

1. 双方建立 WebSocket 连接：client 连接 server 的 WebSocket URL
2. 登记信息：消息格式和示例见下文。使用 JSON 对象传递消息。身份为 `browser`、`video` 或 `tracker`，每种身份最多同时登记一个连接。

### 消息格式

client -> server

```json
{
  "type": "register",
  "message": "<登记的身份>"
}
```

server -> client

若成功

```json
{
  "type": "registered",
  "message": "<登记的身份>"
}
```

失败场景见文末

### 登记示例

以浏览器登记为例

建立 WebSocket 连接后先发送登记消息：

```json
{
  "type": "register",
  "role": "browser"
}
```

server 登记成功后向该连接回复：

成功

```json
{
  "type": "registered",
  "role": "browser"
}
```

失败场景见文末


## 服务器转发信令

登记成功之后，server 就可以 relay client 的信令

发送方提交以下消息，server 将其转发给 `dest` 对应的已登记连接：

```json
{
  "type": "signal",
  "src": "<发送者身份>",
  "dest": "<接收者身份>",
  "payload": "<客户端自定义负载>"
}
```

接收方将收到完全同样一致的消息

### payload 格式

本工程中信令服务器目的是建立 peer connection(webrtc), 所以 payload 格式如下:

假设有客户端 A 和 B, A 为主动发起方

A -> B

```json
{"type": "request"}
```

B -> A

```json
{
  "type": "offer",
  "sdp": "<由 WebRTC 实现生成的 SDP 文本>"
}
```

A -> B

```json
{
  "type": "answer",
  "sdp": "<由 WebRTC 实现生成的 SDP 文本>"
}
```

## 失败场景

错误包括 JSON 或消息格式不合法、消息类型不支持、未登记、来源与登记身份不一致、目标无效或未连接，以及发送失败。

server 将以下错误回复给要发送该消息的客户端

```json
{
  "type": "error",
  "message": "错误日志"
}
```
