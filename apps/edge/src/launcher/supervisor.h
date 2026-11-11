#pragma once

#include <string>
#include <vector>

namespace lingmu::launcher {

struct ChildProcess {
    std::string name;
    std::string path;
};

// 按传入顺序启动全部子进程并监督；任一子进程退出或收到停止信号后，
// 通知其余子进程停止，等待退出超过时限再强制结束。
// 返回首个非零子进程退出码；全部正常退出返回 0。启动失败抛出异常。
int supervise(const std::vector<ChildProcess>& processes);

}  // namespace lingmu::launcher
