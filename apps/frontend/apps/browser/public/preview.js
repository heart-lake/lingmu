const video = document.querySelector("#video");
const status = document.querySelector("#status");
const play = document.querySelector("#play");
const signaling = new URL(location.href);
signaling.protocol = location.protocol === "https:" ? "wss:" : "ws:";
signaling.port = "8081";
signaling.pathname = "/";
signaling.search = "";
signaling.hash = "";

let session = null;
let retryTimer = null;

function show(message) {
  status.textContent = message;
  status.hidden = !message;
}

function disconnect() {
  clearTimeout(retryTimer);
  retryTimer = null;
  const previous = session;
  session = null;
  if (!previous)
    return;

  clearTimeout(previous.startupTimer);
  clearInterval(previous.playbackTimer);
  previous.socket.close();
  previous.peer?.close();
  video.onplaying = null;
  video.srcObject = null;
  play.hidden = true;
}

function reconnect(current) {
  if (current !== session)
    return;
  disconnect();
  show("连接已断开，正在重连…");
  retryTimer = setTimeout(connect, 750);
}

function playVideo(current) {
  video.play().catch(error => {
    if (current !== session || error.name !== "NotAllowedError")
      return;
    clearTimeout(current.startupTimer);
    show("浏览器需要点按以播放视频");
    play.hidden = false;
  });
}

function receiveTrack(current, event) {
  if (current !== session || event.track.kind !== "video")
    return;
  if ("jitterBufferTarget" in event.receiver)
    event.receiver.jitterBufferTarget = 0;
  else if ("playoutDelayHint" in event.receiver)
    event.receiver.playoutDelayHint = 0;

  event.track.onended = () => reconnect(current);
  video.onplaying = () => {
    if (current !== session)
      return;
    clearTimeout(current.startupTimer);
    play.hidden = true;
    show("");
  };
  video.srcObject = event.streams[0] ?? new MediaStream([event.track]);
  playVideo(current);

  // 浏览器可能在网络切换后仍报告 connected。播放计数停滞时重新协商。
  let previousFrames = null;
  current.playbackTimer = setInterval(() => {
    if (document.hidden || video.paused || !video.videoWidth) {
      previousFrames = null;
      return;
    }
    const frames = video.getVideoPlaybackQuality?.().totalVideoFrames ?? video.currentTime;
    if (frames === previousFrames)
      reconnect(current);
    previousFrames = frames;
  }, 2500);
}

async function answer(current, offer) {
  const peer = new RTCPeerConnection({ iceServers: [] });
  current.peer = peer;
  peer.ontrack = event => receiveTrack(current, event);
  peer.onconnectionstatechange = () => {
    if (["failed", "disconnected", "closed"].includes(peer.connectionState))
      reconnect(current);
  };
  // 将本地候选随 answer 一并发送；局域网连接只需要主机候选。
  function sendAnswer() {
    if (current !== session || peer.iceGatheringState !== "complete" || current.answered)
      return;
    current.answered = true;
    current.socket.send(JSON.stringify(peer.localDescription));
  }
  peer.onicegatheringstatechange = sendAnswer;
  await peer.setRemoteDescription(offer);
  await peer.setLocalDescription(await peer.createAnswer());
  sendAnswer();
}

function connect() {
  if (session)
    return;
  if (!window.RTCPeerConnection) {
    show("当前浏览器不支持 WebRTC 视频预览");
    return;
  }

  if (status.hidden)
    show("正在连接摄像头…");
  const socket = new WebSocket(signaling);
  const current = { socket, peer: null, answered: false };
  session = current;
  current.startupTimer = setTimeout(() => reconnect(current), 12000);
  socket.onopen = () => socket.send(JSON.stringify({ type: "request" }));
  socket.onmessage = async event => {
    if (current !== session || current.peer)
      return;
    try {
      const message = JSON.parse(event.data);
      if (message.type === "offer")
        await answer(current, message);
    } catch {
      reconnect(current);
    }
  };
  socket.onclose = () => reconnect(current);
}

play.onclick = () => playVideo(session);
window.addEventListener("pagehide", disconnect);
window.addEventListener("pageshow", connect);
connect();
