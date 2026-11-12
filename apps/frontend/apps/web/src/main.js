import { connectSignaling, sendSignal } from "./signaling.js";
import { createControlPanel } from "./control.js";
import { createDetectionOverlay } from "./detection_overlay.js";
import { createTuningPanel } from "./tuning.js";

const output = document.getElementById("output");
const startPreview = document.getElementById("start-preview");
const offer = document.getElementById("offer");
const answer = document.getElementById("answer");
const connectionState = document.getElementById("connection-state");
const video = document.getElementById("video");
const videoState = document.getElementById("video-state");
const videoStats = document.getElementById("video-stats");
const controlState = document.getElementById("control-state");

function connection(role, button, state, remoteOffer, localAnswer) {
  return {
    role, button, state, offer: remoteOffer, answer: localAnswer,
    requestSent: false, offerReceived: false, stopped: false, pc: null,
    socket: null, cancelIceGathering: null, channel: null
  };
}

const connections = {
  video: connection("video", startPreview, connectionState, offer, answer),
  controller: connection("controller", document.getElementById("connect-controller"),
    document.getElementById("controller-connection-state"),
    document.getElementById("controller-offer"), document.getElementById("controller-answer"))
};

function sendControlText(text) {
  const channel = connections.controller.channel;
  if (!channel || channel.readyState !== "open")
    return false;

  try {
    channel.send(text);
    return true;
  } catch (error) {
    show("发送 control 消息失败：" + error.message);
    return false;
  }
}

const detectionOverlay = createDetectionOverlay(
  document.getElementById("detection-overlay"));
const controlPanel = createControlPanel({ send: sendControlText });
const tuningPanel = createTuningPanel({ send: sendControlText });

let pageClosing = false;
let videoTrack = null;
let videoFrameCallback = null;
let videoStatsTimer = null;

function show(text) {
  output.textContent += text + "\n";
}

function stopVideoStatistics() {
  if (videoFrameCallback !== null) {
    video.cancelVideoFrameCallback(videoFrameCallback);
    videoFrameCallback = null;
  }

  clearInterval(videoStatsTimer);
  videoStatsTimer = null;
}

function clearVideo() {
  stopVideoStatistics();

  if (videoTrack) {
    videoTrack.onunmute = null;
    videoTrack.onmute = null;
    videoTrack.onended = null;
    videoTrack = null;
  }

  video.onplaying = null;
  video.onwaiting = null;
  video.onpause = null;
  video.onerror = null;
  video.pause();
  video.srcObject = null;
  videoState.textContent = "未接收视频";
  videoStats.textContent = "等待视频帧";
}

function startVideoStatistics(pc, track) {
  if (typeof video.requestVideoFrameCallback === "function") {
    let firstPresentedFrame = null;
    let lastUpdate = 0;

    function onFrame(now, metadata) {
      videoFrameCallback = null;
      if (connections.video.pc !== pc || videoTrack !== track)
        return;

      if (firstPresentedFrame === null)
        firstPresentedFrame = metadata.presentedFrames - 1;

      if (lastUpdate === 0 || now - lastUpdate >= 1000) {
        const frames = metadata.presentedFrames - firstPresentedFrame;
        videoStats.textContent = `${video.videoWidth}×${video.videoHeight}，已呈现 ${frames} 帧`;
        lastUpdate = now;
      }

      videoFrameCallback = video.requestVideoFrameCallback(onFrame);
    }

    videoFrameCallback = video.requestVideoFrameCallback(onFrame);
  } else if (typeof video.getVideoPlaybackQuality === "function") {
    videoStatsTimer = setInterval(() => {
      if (connections.video.pc !== pc || videoTrack !== track)
        return;

      const frames = video.getVideoPlaybackQuality().totalVideoFrames;
      videoStats.textContent = `${video.videoWidth}×${video.videoHeight}，累计视频帧数 ${frames}`;
    }, 1000);
  } else
    videoStats.textContent = "当前浏览器不支持视频帧数统计";
}

function playVideo(pc, track) {
  video.play().catch((error) => {
    if (connections.video.pc !== pc || videoTrack !== track || pageClosing)
      return;

    videoState.textContent = "播放未开始，请点击视频中的播放按钮";
    show("视频播放未开始：" + error.message);
  });
}

function receiveVideoTrack(pc, event) {
  if (connections.video.pc !== pc || pageClosing || event.track.kind !== "video")
    return;

  clearVideo();
  const track = event.track;
  videoTrack = track;
  video.srcObject = event.streams[0] || new MediaStream([track]);
  videoState.textContent = "已添加视频轨道，等待视频数据";

  video.onplaying = () => {
    videoState.textContent = "正在播放";
  };
  video.onwaiting = () => {
    videoState.textContent = "等待视频数据";
  };
  video.onpause = () => {
    videoState.textContent = "已暂停";
  };
  video.onerror = () => {
    videoState.textContent = "视频播放错误";
    show("视频播放错误：" + (video.error?.message || "未知错误"));
  };
  track.onunmute = () => {
    show("视频轨道开始接收数据");
    playVideo(pc, track);
  };
  track.onmute = () => {
    videoState.textContent = "视频轨道暂时没有数据";
  };
  track.onended = () => {
    clearVideo();
    videoState.textContent = "视频轨道已结束";
  };

  startVideoStatistics(pc, track);
  playVideo(pc, track);
}

function closeSignaling(connection) {
  const socket = connection.socket;
  connection.socket = null;
  if (!socket)
    return;

  socket.onopen = null;
  socket.onmessage = null;
  socket.onclose = null;
  socket.onerror = null;
  if (socket.readyState === WebSocket.CONNECTING || socket.readyState === WebSocket.OPEN)
    socket.close();
}

function closePeerConnection(connection, state = "closed") {
  connection.stopped = true;
  if (connection.cancelIceGathering)
    connection.cancelIceGathering();

  const pc = connection.pc;
  connection.pc = null;
  if (connection.channel) {
    connection.channel.onopen = null;
    connection.channel.onclose = null;
    connection.channel.onerror = null;
    connection.channel.onmessage = null;
    connection.channel.close();
    connection.channel = null;
  }

  if (connection.role === "video")
    clearVideo();
  else {
    controlState.textContent = "未建立";
    controlPanel.setConnected(false);
    tuningPanel.setConnected(false);
    detectionOverlay.clear();
  }

  if (connection.requestSent)
    connection.state.textContent = state;

  if (pc) {
    pc.onconnectionstatechange = null;
    pc.ontrack = null;
    pc.ondatachannel = null;
    pc.close();
    if (connection.role === "video")
      videoState.textContent = "视频连接已" + (state === "failed" ? "失败" : "关闭");
  }

  closeSignaling(connection);
}

function closeConnections() {
  for (const connection of Object.values(connections)) {
    connection.button.disabled = true;
    closePeerConnection(connection);
  }
}

function requireActiveConnection(connection, pc) {
  if (pageClosing || !connection.socket || connection.pc !== pc ||
      pc.connectionState === "closed" || pc.connectionState === "failed" ||
      connection.socket.readyState !== WebSocket.OPEN)
    throw new Error("协商已终止，不能继续发送 answer");
}

function waitForIceGathering(connection, pc) {
  return new Promise((resolve, reject) => {
    let settled = false;
    let timer;

    function finish(error) {
      if (settled)
        return;

      settled = true;
      clearTimeout(timer);
      pc.removeEventListener("icegatheringstatechange", check);
      pc.removeEventListener("connectionstatechange", check);
      if (connection.cancelIceGathering === cancel)
        connection.cancelIceGathering = null;

      if (error)
        reject(error);
      else
        resolve();
    }

    function check() {
      if (connection.pc !== pc || pc.connectionState === "closed" || pc.connectionState === "failed")
        finish(new Error("连接已关闭或失败，ICE 候选收集终止"));
      else if (pc.iceGatheringState === "complete")
        finish();
    }

    const cancel = () => finish(new Error("连接已关闭，ICE 候选收集终止"));
    connection.cancelIceGathering = cancel;
    pc.addEventListener("icegatheringstatechange", check);
    pc.addEventListener("connectionstatechange", check);
    timer = setTimeout(() => finish(new Error("ICE 候选收集超时，请按人工恢复流程重新连接")), 10000);
    check();
  });
}

function receiveControlChannel(connection, pc, event) {
  const channel = event.channel;
  if (connection.pc !== pc || pageClosing || channel.label !== "control" || connection.channel) {
    channel.close();
    return;
  }

  connection.channel = channel;
  const update = () => {
    if (connection.pc !== pc || connection.channel !== channel || pageClosing)
      return;

    controlState.textContent = channel.readyState;
    const open = channel.readyState === "open";
    controlPanel.setConnected(open);
    tuningPanel.setConnected(open);
    if (!open)
      detectionOverlay.clear();
  };
  channel.onopen = update;
  channel.onclose = update;
  channel.onmessage = (event) => {
    if (connection.pc === pc && connection.channel === channel && !pageClosing)
      handleControlMessage(String(event.data));
  };
  channel.onerror = () => {
    if (connection.pc === pc && connection.channel === channel) {
      controlState.textContent = "error";
      controlPanel.setConnected(false);
      tuningPanel.setConnected(false);
      detectionOverlay.clear();
      show("controller control 通道发生错误");
    }
  };
  update();
}

function handleControlMessage(text) {
  let message;
  try {
    message = JSON.parse(text);
  } catch {
    show("忽略无法解析的 control 消息");
    return;
  }
  if (!message || typeof message !== "object" || Array.isArray(message))
    return;

  if (message.type === "status")
    controlPanel.applyStatus(message);
  else if (message.type === "detection")
    detectionOverlay.draw(message);
  else if (message.type === "parameters")
    tuningPanel.applyParameters(message);
  else
    show("收到未知 control 消息类型：" + message.type);
}

async function answerOffer(connection, payload) {
  const pc = new RTCPeerConnection({ iceServers: [] });
  connection.pc = pc;
  connection.state.textContent = pc.connectionState;

  pc.onconnectionstatechange = () => {
    if (connection.pc !== pc)
      return;

    connection.state.textContent = pc.connectionState;
    show(connection.role + " WebRTC 连接状态：" + pc.connectionState);

    if (pc.connectionState === "failed" || pc.connectionState === "closed")
      closePeerConnection(connection, pc.connectionState);
  };
  if (connection.role === "video")
    pc.ontrack = (event) => receiveVideoTrack(pc, event);
  else
    pc.ondatachannel = (event) => receiveControlChannel(connection, pc, event);

  await pc.setRemoteDescription(payload);
  requireActiveConnection(connection, pc);
  const localAnswer = await pc.createAnswer();
  requireActiveConnection(connection, pc);
  await pc.setLocalDescription(localAnswer);
  requireActiveConnection(connection, pc);
  await waitForIceGathering(connection, pc);
  requireActiveConnection(connection, pc);

  const description = pc.localDescription;
  if (!description || description.type !== "answer" || !description.sdp.trim())
    throw new Error("未生成有效的本地 answer");

  sendSignal(connection.socket, { type: "answer", sdp: description.sdp });
  connection.answer.textContent = description.sdp;
  show("已向 " + connection.role + " 发送包含完整 ICE 候选的 answer，等待 WebRTC 连接建立");
}

async function receiveMessage(connection, text) {
  if (pageClosing || !connection.socket ||
      connection.socket.readyState !== WebSocket.OPEN)
    return;

  try {
    const message = JSON.parse(text);
    if (!message || typeof message !== "object" || Array.isArray(message))
      throw new Error("消息必须是 JSON 对象");

    if (message.type !== "offer")
      throw new Error("预期收到 offer");
    if (!connection.requestSent || connection.stopped)
      throw new Error("offer 与当前 " + connection.role + " 请求不匹配");
    if (typeof message.sdp !== "string" || !message.sdp.trim())
      throw new Error("offer 必须包含 SDP 文本");

    if (connection.offerReceived) {
      show("忽略重复的 " + connection.role + " offer");
      return;
    }

    connection.offerReceived = true;
    connection.offer.textContent = message.sdp;
    show("已收到 " + connection.role + " 的 offer，正在生成 answer");
    await answerOffer(connection, message);
  } catch (error) {
    connection.button.disabled = true;
    closePeerConnection(connection, "failed");
    if (!pageClosing)
      show("消息处理失败：" + error.message);
  }
}

function handleSignalingClose(connection) {
  if (!connection.socket)
    return;

  connection.socket = null;
  if (!pageClosing)
    show(connection.role + " 信令连接已断开");
  closePeerConnection(connection, "failed");
}

function requestConnection(connection) {
  if (pageClosing || connection.requestSent || connection.button.disabled)
    return;

  // 每个身份在一次页面连接中只请求一次，两条直连信令可以同时协商。
  connection.requestSent = true;
  connection.button.disabled = true;
  try {
    connection.socket = connectSignaling(connection.role, {
      onOpen: () => {
        show("已连接 " + connection.role + " 信令端点");
        try {
          sendSignal(connection.socket, { type: "request" });
          show("已请求 " + connection.role + "，等待 offer");
        } catch (error) {
          closePeerConnection(connection, "failed");
          show("发送 " + connection.role + " 请求失败：" + error.message);
        }
      },
      onMessage: (text) => receiveMessage(connection, text),
      onClose: () => handleSignalingClose(connection),
      onError: () => {
        if (!pageClosing)
          show(connection.role + " 信令连接发生错误");
      }
    });
  } catch (error) {
    closePeerConnection(connection, "failed");
    show("创建 " + connection.role + " 信令连接失败：" + error.message);
  }
}

for (const connection of Object.values(connections))
  connection.button.addEventListener("click", () => requestConnection(connection));

window.addEventListener("pagehide", () => {
  pageClosing = true;
  closeConnections();
});
