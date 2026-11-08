import { connectSignaling } from "./signaling.js";

const output = document.getElementById("output");

function show(text) {
  output.textContent += text + "\n";
}

connectSignaling({
  onOpen: () => show("连接成功"),
  onMessage: show,
  onClose: () => show("连接已断开"),
  onError: () => show("连接发生错误")
});
