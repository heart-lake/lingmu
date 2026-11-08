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
  "src": "browser",
  "dest": "video",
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

## 错误回复

server 将错误回复给提交该消息的连接：

```json
{
  "type": "error",
  "message": "目标未连接：video"
}
```

错误包括 JSON 或消息格式不合法、消息类型不支持、未登记、来源与登记身份不一致、目标无效或未连接，以及发送失败。`message` 为可显示的错误说明。
