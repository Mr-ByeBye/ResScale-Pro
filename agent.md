# ResScale Pro 开发约定

- 使用 C++20、Win32、Dear ImGui 和 CMake，发布 Windows x64 Release。
- 使用 MSVC 静态运行库，Release 使用 `/MT`，Debug 使用 `/MTd`。项目和第三方代码编译进 `ResScale.exe`。Win32、Direct3D 等 Windows 系统 DLL 由操作系统提供。
- 方案与偏好保存在 EXE 所在目录的 config 中，语言包放在 lang 中。项目自身不使用注册表或 AppData。显示切换使用 Windows 动态设置接口。发布物只需 `ResScale.exe`，缺失的配置和内置语言文件由程序启动时生成，已有文件保留。
- 界面、托盘和全局快捷键共用显示切换流程。改动显示设置前校验目标与模式，保留试用、读回验证和恢复路径。
- 交付前构建 Release 并运行 CTest。涉及显示驱动的改动需要实机验证并记录已验证的范围。

- 试用或静默切换前，由同一 EXE 的独立恢复进程接收内存快照。主进程意外退出时恢复旧显示设置，确认或正常回滚后解除保护。
- Git 只提交源码、测试、CMake 配置、语言包和图标等项目资源。本机 config、构建目录、EXE 和 ZIP 属于本地产物。正式发布统一使用 out/ResScale.exe，替换同一文件，保留 out 中现有的 config 和 lang。

## 本地构建

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix out
```
