# ResScale Pro

ResScale Pro 是一款 Windows x64 便携工具，用来切换屏幕分辨率、刷新率和缩放比例。可以为单个显示器保存方案，也可以保存包括排列和主屏在内的多屏布局。

- 从界面、系统托盘或全局快捷键切换方案，也可通过命令行调用已确认的方案。在方案管理中点击快捷键按钮，即可录入自定义组合。
- 试用新的显示设置时，15 秒内未确认会自动恢复。独立恢复进程可在试用时主程序意外退出后尝试恢复原设置。
- 支持简体中文、繁體中文和 English。可将自定义语言包放入 `lang/`。

## 使用

从发布目录 `out/` 取出 `ResScale.exe`，放到可写的文件夹运行。首次运行会在 EXE 旁创建 `lang/` 和 `config/settings.json`。升级时替换 EXE 即可，已有方案和语言文件会保留。

## 构建

需要 Visual Studio 2022 C++ 工具链及 CMake 3.24 或更高版本。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix out
```

Mobius © Mrx.la
