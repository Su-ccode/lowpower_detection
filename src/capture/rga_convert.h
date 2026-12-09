/**
 * @file rga_convert.h
 * @brief V4L2 像素转换接口
 *
 * 声明从采集缓冲转换至 BGR 工作区的接口，以及 BGR 的旋转和镜像接口。
 */

#ifndef LOW_POWER_CAPTURE_RGA_CONVERT_H
#define LOW_POWER_CAPTURE_RGA_CONVERT_H

#include "capture/bgr_frame.h"
#include "capture/v4l2_capture.h"

namespace lpd {

// 将一帧借用的 V4L2 数据转换为 BGR。成功时 backend 返回实际使用的模块名。
int convertCapturedFrameToBgr(const CapturedFrame& frame, BgrFrame* output, const char** backend = nullptr);
int applyBgrTransform(BgrFrame* frame, bool mirror, int rotation);

} // namespace lpd

#endif // LOW_POWER_CAPTURE_RGA_CONVERT_H
