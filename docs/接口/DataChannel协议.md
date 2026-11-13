# DataChannel 协议

本文定义客户端与 Controller 之间当前使用的业务协议。连接协商见[信令协议](信令协议.md)。

## 通道

Controller 创建名为 `control` 的可靠、有序 DataChannel，双向传输 UTF-8 JSON 文本，每条消息为一个对象，以 `type` 区分类型。视频使用独立的 WebRTC 视频连接。

## 客户端 → Controller

### 控制

| 用途 | 消息 |
| --- | --- |
| 切换模式 | `{"type":"mode","mode":"auto"}`，或 `"mode":"manual"` |
| 停止运动 | `{"type":"stop"}` |
| 手动速度 | `{"type":"manual","pan_deg_s":20,"tilt_deg_s":-20}` |

`pan_deg_s`、`tilt_deg_s` 为有限数值，分别表示水平、俯仰角速度，单位 °/s，按各轴速度上限限幅。手动运动只在 MANUAL 模式生效，不隐式切换模式；持续运动需周期刷新（建议 50 ms），超时归零，松开或失焦时发送双轴零速度。

`stop` 保留当前模式并输出零速度；后续模式请求或新的手动输入解除停止。普通控制无请求 ID 和逐条确认，模式及停止请求处理后通过 `status` 反馈。

### 在线调参

读取：

```json
{"type":"get_parameters","protocol_version":1,"request_id":"read-1"}
```

应用并保存完整的两轴参数：

```json
{
  "type":"set_parameters","protocol_version":1,"request_id":"set-1","version":1,
  "parameters":{
    "pan":{"kp":0.4,"deadzone_pixels":3,"max_speed_deg_s":60},
    "tilt":{"kp":-0.2,"deadzone_pixels":3,"max_speed_deg_s":20}
  }
}
```

- `protocol_version` 固定为整数 `1`；`request_id` 为客户端生成的请求标识，长度 1～64，仅允许 ASCII 字母、数字及 `_.:-`。
- `version` 必须填写最近读取的参数版本，为 1～9007199254740991 的整数；版本不匹配或已达上限时拒绝更新。
- `pan`、`tilt` 的三个字段均必填，数值必须有限。范围和单位如下，客户端也应读取回复中的 `limits`。

| 字段 | 单位 | 范围（含端点） |
| --- | --- | --- |
| `kp` | °/(s·像素)，正负决定控制方向 | -100～100 |
| `deadzone_pixels` | 像素 | 0～4096 |
| `max_speed_deg_s` | °/s | 0～87.89 |

## Controller → 客户端

### 状态 `status`

```json
{
  "type":"status","mode":"AUTO","stop_active":false,
  "pan_deg_s":0,"tilt_deg_s":0,"gimbal_ready":true,
  "control_rate_hz":50,"updates":100,
  "detections_received":60,"detections_accepted":58
}
```

`mode` 为 `AUTO` 或 `MANUAL`；`stop_active` 为停止标志，`gimbal_ready` 表示执行链路是否就绪。速度为控制计算值，非电机实测值。`control_rate_hz` 为控制频率；三个计数依次为控制更新次数、收到检测次数、AUTO 接纳检测次数。通道打开、模式及停止请求处理后、运行期间约每秒发送状态。

### 检测结果 `detection`

```json
{
  "type":"detection","frame_id":42,"capture_timestamp_us":123456789,
  "image_width":640,"image_height":480,"target":"person",
  "boxes":[{"left":100,"top":80,"right":220,"bottom":400,"score":0.95}]
}
```

结果由 Detector 经 DDS 发给 Controller 后转发。`frame_id` 为源图像帧号，`capture_timestamp_us` 为板端单调时钟的采集时间（微秒）；框坐标为该图像的像素坐标，`score` 为置信度，`target` 为检测类别。只转发最新结果，不保证逐帧发送；`boxes:[]` 表示未检测到目标。

### 参数快照与确认 `parameters`

```json
{
  "type":"parameters","protocol_version":1,"request_id":"set-1","ok":true,"version":2,
  "parameters":{
    "pan":{"kp":0.4,"deadzone_pixels":3,"max_speed_deg_s":60},
    "tilt":{"kp":-0.2,"deadzone_pixels":3,"max_speed_deg_s":20}
  },
  "limits":{
    "kp":{"min":-100,"max":100},
    "deadzone_pixels":{"min":0,"max":4096},
    "max_speed_deg_s":{"min":0,"max":87.89}
  }
}
```

读取和更新均回复此消息，包含当前生效参数、版本及范围；`request_id` 回显请求标识。通道打开时主动推送一次，`request_id` 为 `null`。

更新成功的 `ok:true` 表示已保存配置，且两轴参数已在控制周期边界整体生效，版本加一。失败时 `ok:false`，附加 `error` 和 `message`，保留原参数及版本。`error` 可为 `unsupported_version`、`invalid_parameters`、`not_ready`、`busy`、`version_conflict` 或 `save_failed`；无法取得请求标识时 `request_id` 为 `null`。

## 异常与断线

无效 JSON、二进制消息及不支持的消息类型直接忽略；调参请求的校验失败通过上述 `parameters` 回复。调参应等待确认后再提交下一次更新；超时、版本冲突或重连后重新读取当前参数，不自动重发未确认的写入。

控制通道断开后清除手动输入，MANUAL 停止运动，AUTO 可继续本地跟踪。
