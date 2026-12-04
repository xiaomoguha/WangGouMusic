// trayhost_mac.h —— macOS 26+：托盘挂到菜单栏歌词的状态项里，应用图标和歌词合成一个整体
// mactrayitem.mm 调，taskbarlyrics_mac.mm 实现。仅 APPLE 平台
#pragma once

#include <QtGlobal>

#ifdef Q_OS_MAC

#import <Cocoa/Cocoa.h>

// 返回 NO = 进程里没有菜单栏歌词的状态项可挂（调用方退回自己建一个独立的状态项）。
// keepAlive：menu 里 target 之类要跟着托盘一起活着的东西，状态项会一直持有着它
BOOL WGMAttachTrayToMenubarLyrics(NSImage *icon, NSString *tooltip, NSMenu *menu, id keepAlive);
void WGMDetachTrayFromMenubarLyrics(void);

#endif // Q_OS_MAC
