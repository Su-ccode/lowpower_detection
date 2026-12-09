/**
 * @file frame_trace.h
 * @brief 逐帧日志接口
 *
 * 通过统一帧身份关联采集和下游处理阶段。逐帧记录默认关闭。
 */

#ifndef LOW_POWER_FRAME_TRACE_H
#define LOW_POWER_FRAME_TRACE_H

#include "utils/types.h"

namespace lpd {

bool frameTraceEnabled();

// 返回日志和抽样 CSV 共用的源时钟域名称。
const char* sourceClockName(SourceClock clock);

// 输出输入边界、队列丢帧或推理结果，携带当前帧的源时间和本机接收时间。
void traceInputFrame(const char* stage, const ChannelFrame& frame, const char* result = "-",
                     const char* module = "-");

}  // namespace lpd

#endif  // LOW_POWER_FRAME_TRACE_H
