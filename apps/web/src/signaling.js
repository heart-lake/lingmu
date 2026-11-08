// 通信模块通过回调通知页面，不直接操作页面元素。
export function connectSignaling({ onOpen, onMessage, onClose, onError }) {
  const protocol = location.protocol === "https:" ? "wss:" : "ws:";
  const socket = new WebSocket(`${protocol}//${location.host}/signaling`);

  socket.addEventListener("open", () => {
    onOpen();
    socket.send(JSON.stringify({
      type: "register",
      role: "browser"
    }));
  });

  socket.addEventListener("message", (event) => onMessage(event.data));
  socket.addEventListener("close", () => onClose());
  socket.addEventListener("error", () => onError());

  return socket;
}

// 收到 registered 回复后调用；socket 是 connectSignaling 返回的连接。
export function sendSignal(socket, dest, payload) {
  if (socket.readyState !== WebSocket.OPEN) {
    throw new Error("WebSocket 尚未连接");
  }
  if (payload === undefined) {
    throw new Error("必须提供 payload");
  }

  socket.send(JSON.stringify({
    type: "signal",
    src: "browser",
    dest,
    payload
  }));
}
