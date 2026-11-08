const http = require("node:http");
const fs = require("node:fs");
const path = require("node:path");
const { WebSocket, WebSocketServer } = require("ws");

// 启动时指定网页目录，首页和 JavaScript 模块都从这里读取。
if (!process.argv[2]) {
  throw new Error("用法：node src/signaling_server.js <网页目录>");
}
const webRoot = fs.realpathSync(process.argv[2]);
if (!fs.statSync(webRoot).isDirectory()) {
  throw new Error("启动参数必须是网页目录");
}

const contentTypes = new Map([
  [".html", "text/html; charset=utf-8"],
  [".js", "text/javascript; charset=utf-8"],
  [".css", "text/css; charset=utf-8"]
]);

// 将请求路径限制在网页目录内，包括符号链接指向的真实文件。
function isWithinWebRoot(filePath) {
  const relative = path.relative(webRoot, filePath);
  return relative !== ".." &&
    !relative.startsWith(".." + path.sep) &&
    !path.isAbsolute(relative);
}

// 根据 URL 返回对应文件；只有根路径 / 对应首页。
const server = http.createServer(async (request, response) => {
  function reply(status, message, headers = {}) {
    response.writeHead(status, {
      "Content-Type": "text/plain; charset=utf-8",
      ...headers
    });
    response.end(message);
  }

  if (request.method !== "GET" && request.method !== "HEAD") {
    reply(405, "Method Not Allowed", { Allow: "GET, HEAD" });
    return;
  }

  try {
    let pathname = decodeURIComponent(new URL(request.url, "http://localhost").pathname);
    if (pathname.includes("\0")) {
      reply(400, "Bad Request");
      return;
    }
    if (pathname === "/") pathname = "/index.html";

    const requestedPath = path.resolve(webRoot, "." + pathname);
    if (!isWithinWebRoot(requestedPath)) {
      reply(403, "Forbidden");
      return;
    }

    const filePath = await fs.promises.realpath(requestedPath);
    if (!isWithinWebRoot(filePath)) {
      reply(403, "Forbidden");
      return;
    }

    const content = await fs.promises.readFile(filePath);
    response.writeHead(200, {
      "Content-Type": contentTypes.get(path.extname(filePath)) || "application/octet-stream",
      "Content-Length": content.length
    });
    response.end(request.method === "HEAD" ? undefined : content);
  } catch (error) {
    if (error instanceof URIError || error.code === "ERR_INVALID_URL") {
      reply(400, "Bad Request");
    } else if (["ENOENT", "ENOTDIR", "EISDIR"].includes(error.code)) {
      reply(404, "Not Found");
    } else if (["EACCES", "EPERM"].includes(error.code)) {
      reply(403, "Forbidden");
    } else {
      console.error(error);
      reply(500, "Internal Server Error");
    }
  }
});

// 在同一个服务上接受 WebSocket 连接。
const sockets = new WebSocketServer({
  server,
  path: "/signaling"
});

// Map 是一张查询表：通过身份找到对应的连接。
const clients = new Map();
const roles = ["browser", "video", "tracker"];

sockets.on("connection", (socket) => {
  // 记录当前连接已经登记的身份。
  let role;

  function reply(message) {
    if (socket.readyState === WebSocket.OPEN) {
      socket.send(JSON.stringify(message));
    }
  }

  socket.on("message", (data) => {
    let message;

    // JSON.parse 把收到的 JSON 文本转换为 JavaScript 对象。
    try {
      message = JSON.parse(data.toString());
    } catch {
      reply({ type: "error", message: "消息必须是合法 JSON" });
      return;
    }

    if (!message || typeof message !== "object" || Array.isArray(message)) {
      reply({ type: "error", message: "消息必须是 JSON 对象" });
      return;
    }

    if (message.type === "register") {
      if (!roles.includes(message.role)) {
        reply({ type: "error", message: "登记消息格式错误" });
        return;
      }
      if (role) {
        reply({ type: "error", message: "当前连接已经登记" });
        return;
      }
      if (clients.has(message.role)) {
        reply({ type: "error", message: "该身份已有连接" });
        return;
      }

      role = message.role;
      clients.set(role, socket);

      console.log("客户端已登记：", role);
      reply({ type: "registered", role });
      return;
    }

    if (message.type !== "signal") {
      reply({ type: "error", message: "不支持的消息类型" });
      return;
    }
    if (!role) {
      reply({ type: "error", message: "请先登记身份" });
      return;
    }
    if (message.src !== role) {
      reply({ type: "error", message: "src 与已登记身份不一致" });
      return;
    }
    if (!roles.includes(message.dest) || !Object.hasOwn(message, "payload")) {
      reply({ type: "error", message: "信令消息格式错误" });
      return;
    }

    const target = clients.get(message.dest);
    if (!target || target.readyState !== WebSocket.OPEN) {
      reply({ type: "error", message: "目标未连接：" + message.dest });
      return;
    }

    // src 使用该连接已登记的身份，payload 按原 JSON 内容转发。
    target.send(JSON.stringify({
      type: "signal",
      src: role,
      dest: message.dest,
      payload: message.payload
    }), (error) => {
      if (error) {
        reply({ type: "error", message: "发送失败：" + message.dest });
      }
    });
  });

  socket.on("close", () => {
    if (role && clients.get(role) === socket) {
      clients.delete(role);
      console.log("客户端已离线：", role);
    }
  });

  socket.on("error", console.error);
});

server.listen(8080, "0.0.0.0");
console.log("点击 http://localhost:8080");
