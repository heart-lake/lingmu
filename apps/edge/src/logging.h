#pragma once

#include <string>

namespace lingmu {

// 每个进程启动时调用一次，配置异步终端日志和 tmp/logs 下的轮转文件。
// 在业务线程和依赖日志的静态单例创建前初始化。
// 关闭日志前须显式停止业务线程；Gimbal 单例通过 shutdown 完成清理。
void init_logging(const std::string& process_name);

}  // namespace lingmu
