加一个开机服务，让它每次启动时把所有 CPU 组设成 performance。下面的服务会排在常见的 Orange Pi、Armbian 和 cpufrequtils 调频服务之后执行。

在 Orange Pi 的 Bash 终端里粘贴执行：

```bash
sudo tee /etc/systemd/system/cpu-performance.service >/dev/null <<'EOF'
[Unit]
Description=Set all CPU frequency policies to performance
After=cpufrequtils.service orangepi-hardware-optimization.service armbian-hardware-optimization.service

[Service]
Type=oneshot
ExecStart=/bin/sh -c 'echo performance | tee /sys/devices/system/cpu/cpufreq/policy*/scaling_governor >/dev/null'

[Install]
WantedBy=multi-user.target
EOF

sudo systemctl daemon-reload
sudo systemctl enable --now cpu-performance.service
```

`enable --now` 会立即执行一次，并设为开机自动运行。现在可以用下面这条命令检查，重启后再运行一次。每个 `policy` 都显示 `:performance` 就生效了。 [systemctl 文档](https://www.freedesktop.org/software/systemd/man/latest/systemctl.html)

```sh
grep -H . /sys/devices/system/cpu/cpufreq/policy*/scaling_governor
```