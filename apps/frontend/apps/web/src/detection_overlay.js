// 在视频上方叠加 controller 转发的检测框；坐标来自检测图像空间。
export function createDetectionOverlay(canvas) {
  const context = canvas.getContext("2d");

  function draw(detection) {
    context.clearRect(0, 0, canvas.width, canvas.height);
    if (!detection || !Array.isArray(detection.boxes) || !detection.boxes.length)
      return;

    const scaleX = canvas.width / detection.image_width;
    const scaleY = canvas.height / detection.image_height;
    context.lineWidth = 2;
    context.strokeStyle = "#00e676";
    context.font = "12px system-ui, sans-serif";
    context.fillStyle = "#00e676";
    for (const box of detection.boxes) {
      const x = box.left * scaleX;
      const y = box.top * scaleY;
      context.strokeRect(x, y, (box.right - box.left) * scaleX,
        (box.bottom - box.top) * scaleY);
      context.fillText(`${Math.round(box.score * 100)}%`,
        x + 3, Math.max(12, y - 4));
    }
  }

  function clear() {
    context.clearRect(0, 0, canvas.width, canvas.height);
  }

  return { draw, clear };
}
