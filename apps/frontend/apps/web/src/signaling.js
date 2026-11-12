// 通信模块通过回调通知页面，不直接操作页面元素。
const signalingPorts = {
  video: 8081,
  controller: 8082
};

export function connectSignaling(role, { onOpen, onMessage, onClose, onError }) {
  if (!Object.hasOwn(signalingPorts, role))
    throw new Error("不支持的信令端点：" + role);

  const protocol = location.protocol === "https:" ? "wss:" : "ws:";
  const socket = new WebSocket(
    `${protocol}//${location.hostname}:${signalingPorts[role]}`
  );

  socket.onopen = onOpen;
  socket.onmessage = (event) => onMessage(event.data);
  socket.onclose = onClose;
  socket.onerror = onError;

  return socket;
}

// socket 是 connectSignaling 返回的连接；这里直接发送协议 payload。
export function sendSignal(socket, payload) {
  if (socket.readyState !== WebSocket.OPEN)
    throw new Error("WebSocket 尚未连接");
  if (payload === undefined)
    throw new Error("必须提供 payload");

  socket.send(JSON.stringify(payload));
}
