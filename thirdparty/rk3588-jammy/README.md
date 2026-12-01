# RK3588 Ubuntu 22.04 link dependencies

The root build extracts `dependencies.tar.gz` into the build directory. It contains the FFmpeg 4.4, MPP and RKNN libraries exported by the target system for linking, and the compatible OpenCV and RGA runtime libraries that go into the deployment package.

The OpenCV 4.5.4 headers and four shared libraries came from the same on-board build against Ubuntu 22.04 FFmpeg. The RGA library is the 1.10.1 Linux AArch64 library from RKNN Toolkit2 2.3.0, matching the repository headers. See the [board compatibility record](../../problem/rk3588-jammy-deployment/README.md).
