# 하나코의 포토그라메트리 lite가 쓰는 프로그램과 라이선스

프로그램 전체는 GPL-3.0 이상으로만 나눠 줄 수 있고(CGAL, Spirula, SuiteSparse의 일부), AI 모델 둘(Depth Anything 3, MoGe-2) 때문에 비상업으로만 쓸 수 있다.

## AI 모델

| 모델 | 쓰는 곳 | 라이선스 | 출처 |
|---|---|---|---|
| Depth Anything 3 (DA3NESTED-GIANT-LARGE-1.1) | 깊이 어림 | CC BY-NC 4.0 (비상업) | [Hugging Face](https://huggingface.co/depth-anything/DA3NESTED-GIANT-LARGE-1.1). 쓰지 않는 부분을 빼고 몸통의 값을 16비트로 바꾼 것을 담는다 |
| MoGe-2 (moge-2-vitl-normal) | 면의 방향 | CC BY-NC-SA 4.0 (비상업) | [Hugging Face](https://huggingface.co/microsoft/moge-2-vitl-normal) |
| SAM 2.1 hiera large | 물체 고르기 | Apache-2.0 | [facebookresearch/sam2](https://github.com/facebookresearch/sam2) |
| ALIKED n16rot (ONNX) | 사진 잇기 | BSD-3-Clause, © 2022 Zhao Xiaoming | [Shiaoming/ALIKED](https://github.com/Shiaoming/ALIKED), 파일은 [COLMAP](https://github.com/colmap/colmap)이 배포한 것 |
| LightGlue (ALIKED용, ONNX) | 사진 잇기 | Apache-2.0, © 2023 ETH Zurich | [cvg/LightGlue](https://github.com/cvg/LightGlue), 파일은 [COLMAP](https://github.com/colmap/colmap)이 배포한 것 |

## 함께 넣는 프로그램

| 프로그램 | 판 | 라이선스 | 출처 |
|---|---|---|---|
| Spirula Studio | 2026.11.27 (Windows Vulkan) | **GPL-3.0** | [소스](https://github.com/harry7557558/spirula-studio/tree/v2026.11.27) |
| Python | 3.11 | PSF | [python.org](https://www.python.org/) |
| PyTorch, torchvision | 2.11.0, 0.26.0 (CUDA 12.8) | BSD-3-Clause | [pytorch.org](https://pytorch.org/) |
| 그 밖의 Python 꾸러미 (NumPy, SciPy, OpenCV, Pillow 등) | | BSD, MIT, Apache-2.0 | 꾸러미마다 `python/Lib/site-packages/*.dist-info`에 원문 |
| FFmpeg 실행 파일 (imageio-ffmpeg 꾸러미에 든 것. Depth Anything 3가 불러온다) | 9.0.2 (gyan.dev essentials) | **GPL-3.0** | [빌드한 곳](https://www.gyan.dev/ffmpeg/builds/) |
| NVIDIA CUDA 13 DLL (cuBLAS, cuSOLVER, cuSPARSE, nvJitLink) | 13.4 | NVIDIA CUDA EULA (재배포할 수 있는 파일) | [EULA](https://docs.nvidia.com/cuda/eula/) |
| ONNX Runtime, DirectML | 1.24.4, 1.15.4 | MIT, Microsoft | NuGet |
| Visual C++ 재배포 파일 | 14.44 | Microsoft | Visual Studio 2022 |

## 앱에 링크한 라이브러리 (vcpkg)

목록은 `tools/get_materials.py`의 `LIBS`, `DLLS`, `NOTICES`와 같다. 라이선스 전문은 `libs/x64-windows/share/*/copyright`에 있고, 배포 묶음의 `licenses` 폴더에 들어간다.

| 라이브러리 | 판 | 라이선스 |
|---|---|---|
| COLMAP | 4.2.1 | BSD-3-Clause |
| Ceres Solver | 2.2.0 | BSD-3-Clause |
| SuiteSparse (CHOLMOD, SPQR 등) | 7.14 | LGPL-2.1 이상, 일부 **GPL-2.0 이상** |
| CGAL | 6.2.1 | **GPL-3.0 이상**, 일부 LGPL-3.0 이상 |
| GMP | 6.3.0 | LGPL-3.0 이상 |
| FFmpeg (avcodec, avformat, avutil, swscale) | 9.1 | LGPL-2.1 이상 |
| OpenCV | 4.14.0 | Apache-2.0 |
| 나머지 (Boost, Eigen, glog, OpenBLAS, OpenImageIO, PoseLib, SQLite, zlib 등) | | BSD, MIT, Apache-2.0, BSL-1.0, MPL-2.0, Zlib, 공유 저작물 |

## 옮겨 온 코드

| 프로젝트 | 라이선스 | 쓴 곳 |
|---|---|---|
| COLMAP | BSD-3-Clause | 텍스처(`app/Scan360Core/src/tex`)는 COLMAP 코드를 복사해 고쳤다. ALIKED와 LightGlue 모델을 부르는 방법은 COLMAP의 ONNX 코드를 참고했다 |
| WebView2 SDK, WIL (NuGet) | BSD-3-Clause, MIT | 앱 화면 |
| nlohmann-json | MIT | 설정과 결과 파일 |
