import { connectSignaling, sendSignal } from "./signaling.js";

const output = document.getElementById("output");
const startPreview = document.getElementById("start-preview");
const offer = document.getElementById("offer");
const answer = document.getElementById("answer");
const connectionState = document.getElementById("connection-state");
const video = document.getElementById("video");
const videoState = document.getElementById("video-state");
const videoStats = document.getElementById("video-stats");

let registered = false;
let requestSent = false;
let offerReceived = false;
let peerConnection = null;
let cancelIceGathering = null;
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
      if (peerConnection !== pc || videoTrack !== track)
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
      if (peerConnection !== pc || videoTrack !== track)
        return;

      const frames = video.getVideoPlaybackQuality().totalVideoFrames;
      videoStats.textContent = `${video.videoWidth}×${video.videoHeight}，累计视频帧数 ${frames}`;
    }, 1000);
  } else
    videoStats.textContent = "当前浏览器不支持视频帧数统计";
}

function playVideo(pc, track) {
  video.play().catch((error) => {
    if (peerConnection !== pc || videoTrack !== track || pageClosing)
      return;

    videoState.textContent = "播放未开始，请点击视频中的播放按钮";
    show("视频播放未开始：" + error.message);
  });
}

function receiveVideoTrack(pc, event) {
  if (peerConnection !== pc || pageClosing || event.track.kind !== "video")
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

function closePeerConnection() {
  if (cancelIceGathering)
    cancelIceGathering();

  const pc = peerConnection;
  peerConnection = null;
  clearVideo();
  if (pc) {
    pc.onconnectionstatechange = null;
    pc.ontrack = null;
    pc.close();
    connectionState.textContent = "closed";
    videoState.textContent = "视频连接已关闭";
  }
}

function requireActiveConnection(pc) {
  if (pageClosing || !registered || peerConnection !== pc ||
      pc.connectionState === "closed" || pc.connectionState === "failed" ||
      socket.readyState !== WebSocket.OPEN)
    throw new Error("协商已终止，不能继续发送 answer");
}

function waitForIceGathering(pc) {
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
      if (cancelIceGathering === cancel)
        cancelIceGathering = null;

      if (error)
        reject(error);
      else
        resolve();
    }

    function check() {
      if (peerConnection !== pc || pc.connectionState === "closed" || pc.connectionState === "failed")
        finish(new Error("连接已关闭或失败，ICE 候选收集终止"));
      else if (pc.iceGatheringState === "complete")
        finish();
    }

    const cancel = () => finish(new Error("连接已关闭，ICE 候选收集终止"));
    cancelIceGathering = cancel;
    pc.addEventListener("icegatheringstatechange", check);
    pc.addEventListener("connectionstatechange", check);
    timer = setTimeout(() => finish(new Error("ICE 候选收集超时，请按人工恢复流程重新连接")), 10000);
    check();
  });
}

async function answerOffer(payload) {
  const pc = new RTCPeerConnection({ iceServers: [] });
  peerConnection = pc;
  connectionState.textContent = pc.connectionState;

  pc.onconnectionstatechange = () => {
    if (peerConnection !== pc)
      return;

    connectionState.textContent = pc.connectionState;
    show("WebRTC 连接状态：" + pc.connectionState);

    if (pc.connectionState === "failed" || pc.connectionState === "closed") {
      clearVideo();
      videoState.textContent = "视频连接已" + (pc.connectionState === "failed" ? "失败" : "关闭");
    }
  };
  pc.ontrack = (event) => receiveVideoTrack(pc, event);

  await pc.setRemoteDescription(payload);
  requireActiveConnection(pc);
  const localAnswer = await pc.createAnswer();
  requireActiveConnection(pc);
  await pc.setLocalDescription(localAnswer);
  requireActiveConnection(pc);
  await waitForIceGathering(pc);
  requireActiveConnection(pc);

  const description = pc.localDescription;
  if (!description || description.type !== "answer" || !description.sdp.trim())
    throw new Error("未生成有效的本地 answer");

  sendSignal(socket, "video", { type: "answer", sdp: description.sdp });
  answer.textContent = description.sdp;
  show("已发送包含完整 ICE 候选的 answer，等待 WebRTC 连接建立");
}

async function receiveMessage(text) {
  try {
    const message = JSON.parse(text);
    if (!message || typeof message !== "object" || Array.isArray(message))
      throw new Error("消息必须是 JSON 对象");

    if (message.type === "registered" && message.role === "browser") {
      registered = true;
      startPreview.disabled = requestSent;
      show("browser 登记成功，可以请求预览");
    } else if (message.type === "error") {
      startPreview.disabled = true;
      closePeerConnection();
      show("服务端错误：" + (typeof message.message === "string" ? message.message : "未知错误"));
    } else if (message.type === "signal") {
      if (!registered || !requestSent || message.src !== "video" || message.dest !== "browser")
        throw new Error("信令与当前预览请求不匹配");

      const payload = message.payload;
      if (!payload || typeof payload !== "object" || Array.isArray(payload) ||
          payload.type !== "offer" || typeof payload.sdp !== "string" || !payload.sdp.trim())
        throw new Error("预期收到包含 SDP 文本的 offer");

      if (offerReceived) {
        show("忽略重复的 video offer");
        return;
      }

      offerReceived = true;
      offer.textContent = payload.sdp;
      show("已收到 video 的 offer，正在生成 answer");
      await answerOffer(payload);
    } else
      throw new Error("不支持的消息类型或登记身份");
  } catch (error) {
    startPreview.disabled = true;
    closePeerConnection();
    if (!pageClosing && socket.readyState === WebSocket.OPEN)
      show("消息处理失败：" + error.message);
  }
}

const socket = connectSignaling({
  onOpen: () => show("连接成功"),
  onMessage: receiveMessage,
  onClose: () => {
    registered = false;
    startPreview.disabled = true;
    closePeerConnection();
    show("连接已断开");
  },
  onError: () => {
    registered = false;
    startPreview.disabled = true;
    closePeerConnection();
    show("连接发生错误");
  }
});

startPreview.addEventListener("click", () => {
  if (!registered || requestSent || startPreview.disabled)
    return;

  // 一次页面连接只发起一次请求，防止重复点击产生并发协商。
  requestSent = true;
  startPreview.disabled = true;
  try {
    sendSignal(socket, "video", { type: "request" });
    show("已请求预览，等待 video 的 offer");
  } catch (error) {
    show("发送预览请求失败：" + error.message);
  }
});

window.addEventListener("pagehide", () => {
  pageClosing = true;
  registered = false;
  startPreview.disabled = true;
  closePeerConnection();
  socket.close();
});
