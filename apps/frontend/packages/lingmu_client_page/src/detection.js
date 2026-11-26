function isDetectionBox(box, width, height) {
  if (!box)
    return false;

  const { left, top, right, bottom, score } = box;
  return [left, top, right, bottom, score].every(Number.isFinite) &&
    left >= 0 && top >= 0 && right > left && bottom > top &&
    right <= width && bottom <= height && score >= 0 && score <= 1;
}

export function parseDetection(text) {
  if (typeof text !== "string")
    return null;

  let message;
  try {
    message = JSON.parse(text);
  } catch {
    return null;
  }
  if (message?.type !== "detection")
    return null;

  const { frame_id, image_width, image_height, boxes } = message;
  if (!Number.isSafeInteger(frame_id) || frame_id < 0 ||
      !Number.isSafeInteger(image_width) || image_width <= 0 ||
      !Number.isSafeInteger(image_height) || image_height <= 0 ||
      !Array.isArray(boxes) || !boxes.every(box => isDetectionBox(box, image_width, image_height)))
    return null;

  return message;
}
