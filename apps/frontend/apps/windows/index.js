import path from "node:path";
import { app, BrowserWindow } from "electron";

app.on("ready", () => {
  const webRoot = app.isPackaged
    ? path.join(process.resourcesPath, "resources")
    : path.join(import.meta.dirname, "node_modules/lingmu-client-page/dist");

  const window = new BrowserWindow();
  window.loadFile(path.join(webRoot, "index.html"), {
    query: { signalingUrl: "ws://192.168.31.2:8081" }
  });
});

app.on("window-all-closed", () => app.quit());
