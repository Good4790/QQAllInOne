/*
 * ObjC 侧：
 *  1) QRCBootProbe —— 保险入口。dyld 的 __mod_init_func 不一定被调用（实测走的是这条 +load），
 *     两条入口都指向同一个 qrc_entry()，谁先到谁初始化。
 *  2) QRCToggleTarget —— 开关的 target。arm64e 上把裸 C 函数指针通过 class_addMethod /
 *     class_replaceMethod 塞进方法表，objc_msgSend 走 PAC 校验时会 trap，所以开关动作改成
 *     真正由编译器编译出来的 ObjC 方法，IMP 由 objc 自己签名。
 */
#import <Foundation/Foundation.h>

extern void qrc_entry(const char *why);
extern void qrc_toggle_from_switch(id sender);
extern void qrc_toggle_row(id sender, int idx);

__attribute__((objc_root_class))
@interface QRCBootProbe
{
    Class isa;
}
+ (void)load;
@end

@implementation QRCBootProbe

+ (void)load
{
    qrc_entry("entry-load");
}

@end

@interface QRCToggleTarget : NSObject
+ (instancetype)shared;
- (void)qaiQQMsgTopAdToggle:(id)sender;
- (void)qaiHideVipCenterToggle:(id)sender;
- (void)qaiHideFreeTrafficToggle:(id)sender;
- (void)qaiHideDressEntranceToggle:(id)sender;
@end

@implementation QRCToggleTarget

+ (instancetype)shared
{
    static QRCToggleTarget *shared;
    if (!shared) shared = [QRCToggleTarget new];
    return shared;
}

- (void)qaiQQMsgTopAdToggle:(id)sender
{
    qrc_toggle_from_switch(sender);
}

- (void)qaiHideVipCenterToggle:(id)sender
{
    qrc_toggle_row(sender, 2);
}

- (void)qaiHideFreeTrafficToggle:(id)sender
{
    qrc_toggle_row(sender, 3);
}

- (void)qaiHideDressEntranceToggle:(id)sender
{
    qrc_toggle_row(sender, 4);
}

@end
