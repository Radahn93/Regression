## What and why / 改了什么、为什么

<!-- The observation that motivated this change. / 促成这次改动的观察。 -->

## Tested on / 测试环境

- Machine / 机器:
- macOS build / macOS 版本号:
- Display and keyboards / 显示器和键盘:

## Checklist / 检查项

- [ ] `./build.sh` passes with no warnings; no unexplained new undefined symbols / 编译通过、无警告，没有无故新增的外部符号
- [ ] `bash tools/check_all.sh` passes (or at least `python3 tools/replay.py .`) / 检查脚本通过（至少离线回放通过）
- [ ] New hooks, calls or offsets verified against Apple's binary for the stated macOS build / 新的钩子、调用或偏移已对照所写 macOS 版本的苹果二进制核对
- [ ] Tested: boot, self tests, several sleeps including a long one / 已测：启动、自检、多次睡眠（含一次长睡眠）
- [ ] No kernel pointers or reversible identifiers published / 没有发布内核指针或可反推的标识
- [ ] `CHANGELOG.md`, `CHANGELOG.zh-CN.md` and both languages of the docs updated / 中英文更新日志和文档已同步更新
