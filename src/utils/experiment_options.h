// 读取默认关闭的实验故障注入参数。所有参数为非负十进制整数。
#ifndef LOW_POWER_EXPERIMENT_OPTIONS_H
#define LOW_POWER_EXPERIMENT_OPTIONS_H

#include <charconv>
#include <cstdlib>
#include <cstring>

namespace lpd {

// 返回指定环境变量的非负整数值。空值或无效值使用 fallback。
inline int experimentOption(const char* name, int fallback = 0) {
    const char* value = std::getenv(name);
    if (!value) return fallback;
    const char* end = value + std::strlen(value);
    int result = 0;
    const auto parsed = std::from_chars(value, end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end && result >= 0 ? result : fallback;
}

}  // namespace lpd

#endif  // LOW_POWER_EXPERIMENT_OPTIONS_H
