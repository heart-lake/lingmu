#pragma once

#include <string>

namespace lingmu::common {

// 每个进程启动时调用一次，配置异步终端日志和 tmp/logs 下的轮转文件。
// 在业务线程和依赖日志的静态单例创建前初始化。
// 业务静态单例须先于 spdlog registry 析构，不可在其析构前关闭日志。
void init_logging(const std::string& process_name);

}  // namespace lingmu::common
