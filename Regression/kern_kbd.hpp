//
//  kern_kbd.hpp
//  Regression — 键盘模块接口
//
#pragma once

namespace kbd {
// 插件启动时调用（pluginStart）：分配资源、注册自检 sysctl
void start();
// 系统唤醒（kIOMessageSystemHasPoweredOn）：按唤醒时刻安排两轮检查
void onWake();
// 即将睡眠（kIOMessageSystemWillSleep）：作废尚未执行的检查，进行中的检查不再发起重置。
// ref = 通知的 powerRef（可为空）。返回要内核等待的微秒数：0 = 不等；非 0 时键盘模块做完入睡前重置后
// 自行调用 acknowledgeSleepWakeNotification(ref) 放行
uint32_t onSleep(void *ref);
// 入睡被取消（kIOMessageSystemWillNotSleep）
void onSleepCancelled();
// 唤醒通知注册结果（由主文件转告）：ok = 已注册；final = 最终失败、不再重试
void setWakeNotifications(bool ok, bool final);
}
