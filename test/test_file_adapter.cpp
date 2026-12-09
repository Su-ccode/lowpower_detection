/**
 * @file test_file_adapter.cpp
 * @brief 固定 MP4 公共帧回归
 *
 * 验证 FileReader 到 FrameHub 的帧身份、时钟和像素缓冲交接。
 */

#include "capture/file_reader.h"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

// 断言在 Release 构建中仍生效，失败时标出破坏的输入契约。
void check(bool pass, const char* message) {
    if (pass) return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

// 加速送帧以缩短回归时间，同时用片段实际媒体时间核对 EOF 和回绕边界。
void replay(const char* path, int count, bool loop) {
    lpd::FrameBuffer<lpd::ChannelFrame> queue(8);
    lpd::FileReader reader(2, path, 120, &queue, loop);
    std::atomic<bool> eof{false};
    int observed = 0;
    reader.setFrameObserver([&](const lpd::ChannelFrame& frame) {
        check(frame.source.key.camera_id == 2, "recording observer must receive camera identity");
        ++observed;
    });
    reader.setEofObserver([&] { eof.store(true); });
    check(reader.open(), "open MP4");
    reader.start();

    int64_t last_timeline = -1;
    int64_t last_receive = 0;
    const int target = count + (loop ? 1 : 0);
    for (int i = 0; i < target; ++i) {
        lpd::ChannelFrame frame;
        check(queue.waitAndPop(frame, 5000), "published frame missing");
        const auto& source = frame.source;
        const auto& key = source.key;
        check(key.source_id == "mp4:2" && key.camera_id == 2 && frame.channel_id == 2,
              "source and camera identifiers");
        check(key.source_epoch == (i < count ? 1U : 2U) &&
              key.frame_id == static_cast<uint64_t>(i % count), "frame identity across playback epochs");
        check(source.timestamp_us && (source.clock == lpd::SourceClock::MEDIA_POSITION ||
              source.clock == lpd::SourceClock::MEDIA_ESTIMATED), "media source timestamps");
        check(source.recv_mono_ns > last_receive && frame.capture_monotonic_ms == source.recv_mono_ns / 1000000,
              "local receive clock");
        check(frame.media_time_ms && *frame.media_time_ms > last_timeline, "continuous replay timeline");
        check(frame.frame.type() == CV_8UC3 && frame.frame.step[0] >= static_cast<size_t>(frame.frame.cols) * 3,
              "public BGR layout");
        check(frame.frame.u != nullptr && !source.driver_sequence, "frame must own decoded OpenCV storage");
        last_timeline = *frame.media_time_ms;
        last_receive = source.recv_mono_ns;
    }
    if (!loop) {
        // 等待 EOF 通知，有限时等待可避免损坏视频让测试挂起。
        for (int i = 0; i < 100 && !eof.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(eof.load() && queue.empty(), "MP4 must end after the expected frame count");
    }
    reader.stop();
    check(observed >= target, "recording observer must run before the inference queue");
    std::cout << "PASS: MP4 frames=" << target << " loop=" << loop
              << " last_timeline_ms=" << last_timeline << '\n';
}

}  // namespace

// 参数为视频路径及正常播完的帧数。分别验证单轮播放和跨轮回绕。
int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " FIXED.mp4 FRAME_COUNT\n";
        return 2;
    }
    const std::string_view text(argv[2]);
    int count = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), count);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || count <= 0) return 2;
    replay(argv[1], count, false);
    replay(argv[1], count, true);
}
