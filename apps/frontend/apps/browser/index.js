import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { networkInterfaces } from "node:os";

const webRoot = fs.realpathSync(process.argv[2] ?? path.join(import.meta.dirname, "public"));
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
const http_server = http.createServer(async (request, response) => {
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

http_server.listen(8080, "0.0.0.0", () => {
  for (const address of networkInterfaces().wlan0 ?? []) {
    if (address.family === "IPv4")
      console.log(`摄像头预览 http://${address.address}:8080/`);
  }
});
