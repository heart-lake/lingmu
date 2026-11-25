import { spawnSync } from "node:child_process";
import { existsSync } from "node:fs";
import { join } from "node:path";

function run(command, args, cwd) {
  const { status, error } = spawnSync(command, args, { cwd, stdio: "inherit" });
  if (error)
    throw error;
  if (status !== 0)
    process.exit(status ?? 1);
}

const appDir = import.meta.dirname;
const androidDir = join(appDir, "android");
const capacitor = join(appDir, "node_modules", "@capacitor", "cli", "bin", "capacitor");
run(process.execPath, [capacitor, existsSync(androidDir) ? "sync" : "add", "android"], appDir);

if (process.platform === "win32")
  run("cmd.exe", ["/d", "/c", "gradlew.bat", ":app:assembleDebug"], androidDir);
else
  run("./gradlew", [":app:assembleDebug"], androidDir);

console.log(join(androidDir, "app", "build", "outputs", "apk", "debug", "app-debug.apk"));
