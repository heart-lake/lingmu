#pragma once

#include <string>

namespace lingmu {

// 每个进程启动时调用一次，配置异步终端日志和 tmp/logs 下的轮转文件。
// 在业务线程开始记录前初始化；业务结束后刷新并调用 spdlog::shutdown()。
void init_logging(const std::string& process_name);

}  // namespace lingmu
