import { reactive } from "vue";
import { connectSignaling, sendSignal } from "./signaling.js";
import { createControlPanel } from "./control.js";
import { createTuningPanel } from "./tuning.js";
import { createClockSync } from "./clock_sync.js";
import { createVideoLatency } from "./video_latency.js";
import { createPerformanceMonitor } from "./performance_monitor.js";
import { createFrameRates } from "./frame_rates.js";
import { parseDetection } from "./detection.js";

const DETECTION_STALE_MS = 500;

// Vue 只追踪显示状态；连接、媒体轨道和 DOM 元素保留为原生对象。
export function createConsoleSession({ controlKeyboardEnabled } = {}) {
  const state = reactive({
    connection: { status: "未连接", disabled: false },
    videoState: "未接收视频",
    videoStats: "等待视频帧",
    controlState: "未建立",
    detection: null,
    output: ""
  });

  const connection = {
    view: state.connection, requestSent: false, offerReceived: false,
    stopped: false, pc: null, socket: null, cancelIceGathering: null,
    controlChannel: null, timeChannel: null, performanceChannel: null, detectionChannel: null,
    receivedTrack: null
  };
  let video = null;
  let mounted = false;
  let eventTarget = null;
  let visibilityTarget = null;

  function sendControlText(text) {
    const channel = connection.controlChannel;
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

  const controlPanel = createControlPanel({ send: sendControlText, keyboardEnabled: controlKeyboardEnabled });
  const tuningPanel = createTuningPanel({ send: sendControlText });
  const frameRates = createFrameRates();
  const performanceMonitor = createPerformanceMonitor({
    onInferenceSample: frameRates.observeInference,
    onSuspend: frameRates.suspendInference
  });
  const clockSync = createClockSync({
    onAnchor(data) {
      videoLatency.acceptAnchor(data);
    },
    onFailure(message) {
      closePeerConnection(connection, "failed");
      state.videoState = message;
      show(message);
    }
  });
  const videoLatency = createVideoLatency({
    toEdgeTime: at => clockSync.toEdgeTime(at)
  });

  let pageClosing = false;
  let videoTrack = null;
  let videoPlaying = false;
  let videoFrameCallback = null;
  let videoStatsTimer = null;
  let videoLatencyTimer = null;
  let detectionTimer = null;

  function show(text) {
    state.output += text + "\n";
  }

  function clearDetection() {
    clearTimeout(detectionTimer);
    detectionTimer = null;
    state.detection = null;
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
    if (!video)
      return;

    videoPlaying = false;
    stopVideoStatistics();
    suspendVideoPresentation("等待视频帧");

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
    state.videoState = "未接收视频";
    state.videoStats = "等待视频帧";
  }

  function suspendVideoPresentation(status) {
    clearDetection();
    videoLatency.suspend(status);
    frameRates.suspendVideo();
  }

  function isVideoPresenting(pc, track) {
    return visibilityTarget?.visibilityState !== "hidden" &&
      pc.connectionState === "connected" && !video.paused && !track.muted;
  }

  function startVideoStatistics(pc, track) {
    if (typeof video.requestVideoFrameCallback === "function") {
      let firstPresentedFrame = null;
      let lastUpdate = 0;

      function onFrame(now, metadata) {
        if (connection.pc !== pc || videoTrack !== track)
          return;

        videoFrameCallback = null;
        if (isVideoPresenting(pc, track)) {
          frameRates.observeVideo(metadata.presentedFrames, now);
          videoLatency.sample(now, metadata);
        }
        if (firstPresentedFrame === null)
          firstPresentedFrame = metadata.presentedFrames - 1;

        if (lastUpdate === 0 || now - lastUpdate >= 1000) {
          const frames = metadata.presentedFrames - firstPresentedFrame;
          state.videoStats = `${video.videoWidth}×${video.videoHeight}，已呈现 ${frames} 帧`;
          lastUpdate = now;
        }

        videoFrameCallback = video.requestVideoFrameCallback(onFrame);
      }

      videoFrameCallback = video.requestVideoFrameCallback(onFrame);
    } else if (typeof video.getVideoPlaybackQuality === "function") {
      videoLatency.setUnsupported();
      videoStatsTimer = setInterval(() => {
        if (connection.pc !== pc || videoTrack !== track)
          return;

        const { totalVideoFrames: frames, droppedVideoFrames = 0 } = video.getVideoPlaybackQuality();
        if (isVideoPresenting(pc, track))
          frameRates.observeVideo(frames - droppedVideoFrames);
        state.videoStats = `${video.videoWidth}×${video.videoHeight}，累计视频帧数 ${frames}`;
      }, 1000);
    } else {
      state.videoStats = "当前浏览器不支持视频帧数统计";
      videoLatency.setUnsupported();
    }
  }

  function playVideo(pc, track) {
    video.play().catch((error) => {
      if (connection.pc !== pc || videoTrack !== track || pageClosing)
        return;

      state.videoState = "播放未开始，请点击视频中的播放按钮";
      show("视频播放未开始：" + error.message);
    });
  }

  function receiveVideoTrack(pc, event) {
    if (connection.pc !== pc || pageClosing || event.track.kind !== "video")
      return;

    // 一次连接只有一条视频时间轴，不能将旧锚点用于新的媒体源。
    if (connection.receivedTrack) {
      if (connection.receivedTrack !== event.track) {
        closePeerConnection(connection, "failed");
        state.videoState = "视频源已变化，请重新建立连接";
      }
      return;
    }
    connection.receivedTrack = event.track;
    clearVideo();
    const track = event.track;
    videoTrack = track;
    video.srcObject = event.streams[0] || new MediaStream([track]);
    state.videoState = "已添加视频轨道，等待视频数据";

    video.onplaying = () => {
      videoPlaying = true;
      state.videoState = "正在播放";
    };
    video.onwaiting = () => {
      videoPlaying = false;
      state.videoState = "等待视频数据";
      suspendVideoPresentation("等待视频数据");
    };
    video.onpause = () => {
      videoPlaying = false;
      state.videoState = "已暂停";
      suspendVideoPresentation("视频已暂停");
    };
    video.onerror = () => {
      videoPlaying = false;
      state.videoState = "视频播放错误";
      suspendVideoPresentation("视频播放错误");
      show("视频播放错误：" + (video.error?.message || "未知错误"));
    };
    track.onunmute = () => {
      show("视频轨道开始接收数据");
      playVideo(pc, track);
    };
    track.onmute = () => {
      state.videoState = "视频轨道暂时没有数据";
      suspendVideoPresentation("视频轨道暂时没有数据");
    };
    track.onended = () => {
      clearVideo();
      state.videoState = "视频轨道已结束";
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

  function closePeerConnection(connection, status = "closed") {
    connection.stopped = true;
    if (connection.cancelIceGathering)
      connection.cancelIceGathering();

    const pc = connection.pc;
    connection.pc = null;
    connection.receivedTrack = null;
    clockSync.detach();
    videoLatency.reset();
    performanceMonitor.setConnected(false);
    performanceMonitor.setTransportAvailable(false);
    for (const key of ["controlChannel", "timeChannel", "performanceChannel", "detectionChannel"]) {
      const channel = connection[key];
      connection[key] = null;
      if (!channel)
        continue;
      channel.onopen = null;
      channel.onclose = null;
      channel.onerror = null;
      channel.onmessage = null;
      channel.close();
    }
    clearVideo();
    state.controlState = "未建立";
    controlPanel.setConnected(false);
    tuningPanel.setConnected(false);

    if (connection.requestSent)
      connection.view.status = status;

    if (pc) {
      pc.onconnectionstatechange = null;
      pc.ontrack = null;
      pc.ondatachannel = null;
      pc.close();
      state.videoState = "连接已" + (status === "failed" ? "失败" : "关闭");
    }

    closeSignaling(connection);
  }

  function closeConnections() {
    connection.view.disabled = true;
    closePeerConnection(connection);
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

  function receiveChannel(pc, event) {
    const channel = event.channel;
    if (connection.pc !== pc || pageClosing) {
      channel.close();
      return;
    }
    if (channel.label === "性能监控" && !connection.performanceChannel) {
      connection.performanceChannel = channel;
      const active = () => connection.pc === pc && connection.performanceChannel === channel && !pageClosing;
      const update = () => {
        if (!active())
          return;
        performanceMonitor.setTransportAvailable(pc.connectionState === "connected");
        performanceMonitor.setConnected(channel.readyState === "open");
      };
      channel.onopen = update;
      channel.onclose = () => {
        if (active())
          performanceMonitor.setConnected(false);
      };
      channel.onerror = channel.onclose;
      channel.onmessage = event => {
        if (active() && channel.readyState === "open")
          performanceMonitor.accept(event.data);
      };
      update();
      return;
    }
    if (channel.label === "time_sync" && !connection.timeChannel) {
      connection.timeChannel = channel;
      clockSync.setTransportAvailable(pc.connectionState === "connected");
      clockSync.attach(channel);
      return;
    }
    if (channel.label === "检测结果" && !connection.detectionChannel) {
      connection.detectionChannel = channel;
      let lastFrameId = -1;
      const active = () => connection.pc === pc && connection.detectionChannel === channel && !pageClosing;
      const detach = () => {
        if (!active())
          return;

        connection.detectionChannel = null;
        channel.onclose = null;
        channel.onerror = null;
        channel.onmessage = null;
        clearDetection();
        channel.close();
      };
      channel.onclose = detach;
      channel.onerror = detach;
      channel.onmessage = event => {
        if (!active() || channel.readyState !== "open")
          return;

        const detection = parseDetection(event.data);
        if (!detection || detection.frame_id <= lastFrameId)
          return;

        lastFrameId = detection.frame_id;
        if (!videoPlaying || !videoTrack || !isVideoPresenting(pc, videoTrack))
          return;
        if (detection.boxes.length === 0) {
          clearDetection();
          return;
        }

        clearTimeout(detectionTimer);
        state.detection = detection;
        detectionTimer = setTimeout(clearDetection, DETECTION_STALE_MS);
      };
      return;
    }
    if (channel.label !== "control" || connection.controlChannel) {
      channel.close();
      return;
    }
    connection.controlChannel = channel;
    const update = () => {
      if (connection.pc !== pc || connection.controlChannel !== channel || pageClosing)
        return;
      state.controlState = channel.readyState;
      const open = channel.readyState === "open";
      controlPanel.setConnected(open);
      tuningPanel.setConnected(open);
    };
    channel.onopen = update;
    channel.onclose = update;
    channel.onerror = () => {
      if (connection.pc !== pc || connection.controlChannel !== channel || pageClosing)
        return;
      closePeerConnection(connection, "failed");
      show("控制通道发生错误");
    };
    update();
  }

  async function answerOffer(connection, payload) {
    const pc = new RTCPeerConnection({ iceServers: [] });
    connection.pc = pc;
    connection.view.status = pc.connectionState;

    pc.onconnectionstatechange = () => {
      if (connection.pc !== pc)
        return;

      connection.view.status = pc.connectionState;
      show("WebRTC 连接状态：" + pc.connectionState);
      performanceMonitor.setTransportAvailable(pc.connectionState === "connected");
      clockSync.setTransportAvailable(pc.connectionState === "connected");
      if (connection.pc !== pc)
        return;

      if (pc.connectionState !== "connected")
        suspendVideoPresentation("视频连接中断，等待恢复");
      if (pc.connectionState === "failed" || pc.connectionState === "closed")
        closePeerConnection(connection, pc.connectionState);
    };
    pc.ontrack = event => receiveVideoTrack(pc, event);
    pc.ondatachannel = event => receiveChannel(pc, event);

    await pc.setRemoteDescription(payload).catch(error => {
      throw new Error("设置远端描述失败：" + error.name, { cause: error });
    });
    requireActiveConnection(connection, pc);
    const localAnswer = await pc.createAnswer();
    requireActiveConnection(connection, pc);
    await pc.setLocalDescription(localAnswer).catch(error => {
      throw new Error("设置本地描述失败：" + error.name, { cause: error });
    });
    requireActiveConnection(connection, pc);
    await waitForIceGathering(connection, pc);
    requireActiveConnection(connection, pc);

    const description = pc.localDescription;
    if (!description || description.type !== "answer" || !description.sdp.trim())
      throw new Error("未生成有效的本地 answer");

    sendSignal(connection.socket, { type: "answer", sdp: description.sdp });
    show("已发送协商响应，等待 WebRTC 连接建立");
  }

  async function receiveMessage(connection, text) {
    if (pageClosing || !connection.socket ||
        connection.socket.readyState !== WebSocket.OPEN)
      return;

    try {
      let message;
      try {
        message = JSON.parse(text);
      } catch {
        throw new Error("收到的信令消息不是有效的 JSON");
      }
      if (!message || typeof message !== "object" || Array.isArray(message))
        throw new Error("消息必须是 JSON 对象");

      if (message.type !== "offer")
        throw new Error("预期收到 offer");
      if (!connection.requestSent || connection.stopped)
        throw new Error("offer 与当前请求不匹配");
      if (typeof message.sdp !== "string" || !message.sdp.trim())
        throw new Error("offer 必须包含 SDP 文本");

      if (connection.offerReceived) {
        show("忽略重复的 offer");
        return;
      }

      connection.offerReceived = true;
      show("已收到设备响应，正在协商 WebRTC 连接");
      await answerOffer(connection, message);
    } catch (error) {
      if (pageClosing || connection.stopped)
        return;

      connection.view.disabled = true;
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
      show("信令连接已断开");
    closePeerConnection(connection, "failed");
  }

  function requestConnection(connection) {
    if (!mounted || pageClosing || connection.requestSent || connection.view.disabled)
      return;

    // 一个页面会话只建立一次连接，视频与四个 DataChannel 共用此连接。
    connection.requestSent = true;
    connection.view.disabled = true;
    connection.view.status = "connecting";
    try {
      connection.socket = connectSignaling({
        onOpen: () => {
          if (pageClosing || connection.stopped || !connection.socket)
            return;

          show("已连接信令端点");
          try {
            sendSignal(connection.socket, { type: "request" });
            show("已请求连接，等待设备响应");
          } catch (error) {
            closePeerConnection(connection, "failed");
            show("发送连接请求失败：" + error.message);
          }
        },
        onMessage: (text) => receiveMessage(connection, text),
        onClose: () => handleSignalingClose(connection),
        onError: () => {
          if (!pageClosing)
            show("信令连接发生错误");
        }
      });
    } catch (error) {
      closePeerConnection(connection, "failed");
      show("创建信令连接失败：" + error.message);
    }
  }

  function updateVisibility() {
    clockSync.setVisible(visibilityTarget?.visibilityState !== "hidden");
    if (visibilityTarget?.visibilityState === "hidden")
      suspendVideoPresentation("页面已隐藏，暂停统计");
  }

  function mount(videoElement, target = window) {
    if (mounted || pageClosing)
      return;

    video = videoElement;
    eventTarget = target;
    visibilityTarget = target.document || null;
    visibilityTarget?.addEventListener("visibilitychange", updateVisibility);
    updateVisibility();
    videoLatencyTimer = setInterval(() => {
      videoLatency.tick();
      performanceMonitor.tick();
      frameRates.tick();
    }, 250);
    controlPanel.mount(target);
    target.addEventListener("pagehide", dispose);
    mounted = true;
  }

  function connect() {
    requestConnection(connection);
  }

  function dispose() {
    if (pageClosing)
      return;

    pageClosing = true;
    // 先释放仍按住的手动输入，再关闭发送通道。
    controlPanel.dispose();
    closeConnections();
    tuningPanel.dispose();
    clockSync.dispose();
    videoLatency.dispose();
    performanceMonitor.dispose();
    frameRates.dispose();
    clearInterval(videoLatencyTimer);
    videoLatencyTimer = null;
    visibilityTarget?.removeEventListener("visibilitychange", updateVisibility);
    visibilityTarget = null;
    eventTarget?.removeEventListener("pagehide", dispose);
    eventTarget = null;
    mounted = false;
    video = null;
  }

  return { state, controlPanel, tuningPanel, clockSync, videoLatency, performanceMonitor, frameRates,
    mount, connect, dispose };
}
