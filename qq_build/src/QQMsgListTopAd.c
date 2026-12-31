/*
 * QQMsgListTopAd —— QQ 彩虹糖（QQAllInOne）扩展模块
 *
 * 1) 在插件「禁用功能」分组末尾追加一行「去除消息界面顶部广告」，
 *    图标沿用「QQ空间去广告」一行的 nosign，右侧 UISwitch 即时生效。
 * 2) 屏蔽消息页顶部广告位：
 *    - QQPushBannerWithQBossManager（Dubhe/QBoss 广告配置，TopNavi 与普通横幅共用）
 *    - MsgListNavigationPart 的 TopNavi 横幅展示入口
 *    - AdvertisementPushBannerObject（旧版 PushBanner 广告对象）
 *
 * 代码不依赖 iOS SDK / UIKit 头文件：所有 Objective-C 运行时与 Foundation 符号
 * 都在运行期用 dlsym 解析，因此可以用任意 Darwin 交叉工具链编译。
 */

#include <stddef.h>
#include <string.h>

/* ---------- 运行期符号 ---------- */
extern void *dlsym(void *, const char *);

#define RTLD_DEFAULT ((void *)-2)

typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef void *Method;
typedef void *IMP;
typedef signed char BOOL;
typedef long NSInteger;
typedef unsigned long NSUInteger;

static id (*p_objc_getClass)(const char *);
static SEL (*p_sel_registerName)(const char *);
static Method (*p_class_getInstanceMethod)(Class, SEL);
static IMP (*p_method_getImplementation)(Method);
static IMP (*p_method_setImplementation)(Method, IMP);
static BOOL (*p_class_addMethod)(Class, SEL, IMP, const char *);
static Class (*p_objc_allocateClassPair)(Class, const char *, size_t);
static void (*p_objc_registerClassPair)(Class);

/* objc_msgSend 同一地址，按返回类型取用 */
static id (*msg_id)(id, SEL, ...);
static void (*msg_void)(id, SEL, ...);
static long (*msg_long)(id, SEL, ...);

#define CLS(n) p_objc_getClass(n)
#define SELN(n) p_sel_registerName(n)

static const char *KEY_ENABLED = "QQAllInOne.MsgListTopAds.Enabled";

static id ns(const char *utf8)
{
    id s = msg_id(CLS("NSString"), SELN("stringWithUTF8String:"), utf8);
    return s;
}

static id defaults(void)
{
    return msg_id(CLS("NSUserDefaults"), SELN("standardUserDefaults"));
}

static int feature_on(void)
{
    id d = defaults();
    if (!d) return 0;
    return msg_long(d, SELN("boolForKey:"), ns(KEY_ENABLED)) ? 1 : 0;
}

static void set_feature(int on)
{
    id d = defaults();
    if (!d) return;
    msg_void(d, SELN("setBool:forKey:"), (id)(long)(on ? 1 : 0), ns(KEY_ENABLED));
    msg_void(d, SELN("synchronize"));
}

/* ---------- 视图树工具 ---------- */
static int is_kind(id obj, const char *cls)
{
    Class c = CLS(cls);
    if (!obj || !c) return 0;
    return msg_long(obj, SELN("isKindOfClass:"), (id)c) ? 1 : 0;
}

static void sweep_banner_views(id view)
{
    if (!view) return;

    if (is_kind(view, "QQPushBannerView_Advertisement")) {
        id delegate = msg_id(view, SELN("pushBannerDelegate"));
        if (delegate && msg_long(delegate, SELN("respondsToSelector:"),
                                 SELN("removeTopNaviBannerAdvertisementByQBoss"))) {
            msg_void(delegate, SELN("removeTopNaviBannerAdvertisementByQBoss"));
        }
        msg_void(view, SELN("setHidden:"), (id)1);
        msg_void(view, SELN("removeFromSuperview"));
        return;
    }

    id subs = msg_id(view, SELN("subviews"));
    if (!subs) return;
    long n = msg_long(subs, SELN("count"));
    for (long i = 0; i < n; i++) {
        sweep_banner_views(msg_id(subs, SELN("objectAtIndex:"), (id)i));
    }
}

static void sweep_all_windows(void)
{
    id app = msg_id(CLS("UIApplication"), SELN("sharedApplication"));
    if (!app) return;
    id windows = msg_id(app, SELN("windows"));
    if (!windows) return;
    long n = msg_long(windows, SELN("count"));
    for (long i = 0; i < n; i++) {
        sweep_banner_views(msg_id(windows, SELN("objectAtIndex:"), (id)i));
    }
}

/* ---------- 插件设置页：新增一行 ---------- */
#define TOOLBOX_SECTION 3
#define TOGGLE_SELECTOR "qaiQQMsgTopAdToggle:"

#define ROW_TITLE "去除消息界面顶部广告"
#define ROW_SUBTITLE "隐藏消息界面顶部的推广横幅，不影响正常会话与消息推送"

static Class page_class;
static long (*orig_rows)(id, SEL, id, long);
static id (*orig_cell)(id, SEL, id, id);
static id (*orig_select)(id, SEL, id, id);
static long (*orig_rowcount)(id, SEL, long);
static id (*orig_toolbox_row)(id, SEL, long, id);

static void toggle_now(int on)
{
    set_feature(on);
    if (on) sweep_all_windows();
}

static void qai_top_ad_toggle(id self, SEL _cmd, id sender)
{
    int on = msg_long(sender, SELN("isOn")) ? 1 : 0;
    toggle_now(on);
}

static long hook_rows(id self, SEL _cmd, id tv, long section)
{
    long n = orig_rows ? orig_rows(self, _cmd, tv, section) : 0;
    if (section == TOOLBOX_SECTION && n > 1) return n + 1;
    return n;
}

static long base_row_count(id self)
{
    if (!orig_rowcount) {
        Method m = p_class_getInstanceMethod(page_class, SELN("qaiGroupRowCount:"));
        if (m) orig_rowcount = (long (*)(id, SEL, long))p_method_getImplementation(m);
    }
    if (!orig_rowcount) return 0;
    return orig_rowcount(self, SELN("qaiGroupRowCount:"), TOOLBOX_SECTION);
}

static id build_row(id self)
{
    if (!orig_toolbox_row) {
        Method m = p_class_getInstanceMethod(page_class, SELN("qaiToolboxRow:visiblePath:"));
        if (m) orig_toolbox_row = (id (*)(id, SEL, long, id))p_method_getImplementation(m);
    }

    long count = base_row_count(self);
    id cell = 0;

    /* 借「QQ空间去广告」那一行做母版：字体、颜色、行高、图标（nosign）完全一致 */
    if (orig_toolbox_row) {
        for (long i = 0; i < count; i++) {
            id probe = orig_toolbox_row(self, SELN("qaiToolboxRow:visiblePath:"), i, (id)0);
            if (!probe) continue;
            id label = msg_id(probe, SELN("textLabel"));
            id text = label ? msg_id(label, SELN("text")) : 0;
            const char *utf8 = text ? (const char *)msg_id(text, SELN("UTF8String")) : 0;
            if (utf8 && strcmp(utf8, "QQ空间去广告") == 0) {
                cell = probe;
                break;
            }
        }
        if (!cell) cell = orig_toolbox_row(self, SELN("qaiToolboxRow:visiblePath:"), 0, (id)0);
    }

    if (!cell) {
        Class cellCls = CLS("UITableViewCell");
        cell = msg_id(msg_id(cellCls, SELN("alloc")),
                      SELN("initWithStyle:reuseIdentifier:"), (id)1, 0);
        id img = msg_id(CLS("UIImage"), SELN("systemImageNamed:"), ns("nosign"));
        id iv = msg_id(cell, SELN("imageView"));
        if (img && iv) msg_void(iv, SELN("setImage:"), img);
    }

    id title = msg_id(cell, SELN("textLabel"));
    if (title) msg_void(title, SELN("setText:"), ns(ROW_TITLE));
    id detail = msg_id(cell, SELN("detailTextLabel"));
    if (detail) msg_void(detail, SELN("setText:"), ns(ROW_SUBTITLE));
    msg_void(cell, SELN("setSelectionStyle:"), (id)0);

    id sw = msg_id(msg_id(CLS("UISwitch"), SELN("alloc")), SELN("init"));
    if (sw) {
        msg_void(sw, SELN("setOn:"), (id)(long)feature_on());
        msg_void(sw, SELN("addTarget:action:forControlEvents:"),
                 self, SELN(TOGGLE_SELECTOR), (id)4096 /* UIControlEventValueChanged */);
        msg_void(cell, SELN("setAccessoryView:"), sw);
    }
    return cell;
}

static id hook_cell(id self, SEL _cmd, id tv, id indexPath)
{
    long section = msg_long(indexPath, SELN("section"));
    long row = msg_long(indexPath, SELN("row"));
    if (section == TOOLBOX_SECTION) {
        long count = base_row_count(self);
        if (count > 0 && row == count + 1) return build_row(self);
    }
    return orig_cell ? orig_cell(self, _cmd, tv, indexPath) : 0;
}

static void hook_select(id self, SEL _cmd, id tv, id indexPath)
{
    long section = msg_long(indexPath, SELN("section"));
    long row = msg_long(indexPath, SELN("row"));
    if (section == TOOLBOX_SECTION) {
        long count = base_row_count(self);
        if (count > 0 && row == count + 1) {
            id cell = msg_id(tv, SELN("cellForRowAtIndexPath:"), indexPath);
            id sw = cell ? msg_id(cell, SELN("accessoryView")) : 0;
            if (sw && is_kind(sw, "UISwitch")) {
                int on = msg_long(sw, SELN("isOn")) ? 0 : 1;
                msg_void(sw, SELN("setOn:animated:"), (id)(long)on, (id)1);
                toggle_now(on);
            }
            msg_void(tv, SELN("deselectRowAtIndexPath:animated:"), indexPath, (id)1);
            return;
        }
    }
    if (orig_select) orig_select(self, _cmd, tv, indexPath);
}

static void install_ui_hooks(void)
{
    if (page_class) return;
    page_class = CLS("QAICoreSettingsPage");
    if (!page_class) return;

    Method m;

    m = p_class_getInstanceMethod(page_class, SELN("tableView:numberOfRowsInSection:"));
    if (m) {
        orig_rows = (long (*)(id, SEL, id, long))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hook_rows);
    }

    m = p_class_getInstanceMethod(page_class, SELN("tableView:cellForRowAtIndexPath:"));
    if (m) {
        orig_cell = (id (*)(id, SEL, id, id))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hook_cell);
    }

    m = p_class_getInstanceMethod(page_class, SELN("tableView:didSelectRowAtIndexPath:"));
    if (m) {
        orig_select = (id (*)(id, SEL, id, id))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hook_select);
    }

    p_class_addMethod(page_class, SELN(TOGGLE_SELECTOR), (IMP)qai_top_ad_toggle, "v@:@");
}

/* 单独线程等待插件 dylib 加载完成后再挂 UI hook（插件与本模块谁先加载都能生效） */
static void (*msg_dbl)(id, SEL, double);
static Class (*p_object_getClass)(id);

static void watch_loop(id self, SEL _cmd)
{
    for (int i = 0; i < 3000; i++) { /* 最多等 5 分钟 */
        if (CLS("QAICoreSettingsPage")) {
            install_ui_hooks();
            return;
        }
        if (msg_dbl) msg_dbl(CLS("NSThread"), SELN("sleepForTimeInterval:"), 0.1);
    }
}

static void start_watcher(void)
{
    Class base = CLS("NSObject");
    if (!base) return;
    Class cls = p_objc_allocateClassPair(base, "QQMsgTopAdWatcher", 0);
    if (!cls) return;
    p_class_addMethod(cls, SELN("watch"), (IMP)watch_loop, "v@:");
    p_objc_registerClassPair(cls);
    id obj = msg_id(msg_id(cls, SELN("alloc")), SELN("init"));
    msg_void(CLS("NSThread"), SELN("detachNewThreadSelector:toTarget:withObject:"),
             SELN("watch"), obj, (id)0);
}

/* ---------- 广告链路 hook ---------- */
static id (*orig_cc)(id, SEL);
static id (*orig_has)(id, SEL);
static id (*orig_need)(id, SEL);
static id (*orig_show_top)(id, SEL);
static id (*orig_setup_top)(id, SEL);
static id (*orig_banner_model)(id, SEL);

static id hook_cc(id self, SEL _cmd)
{
    if (feature_on()) return 0;
    return orig_cc ? orig_cc(self, _cmd) : 0;
}

static id hook_has(id self, SEL _cmd)
{
    if (feature_on()) return 0;
    return orig_has ? orig_has(self, _cmd) : 0;
}

static id hook_need(id self, SEL _cmd)
{
    if (feature_on()) return 0;
    return orig_need ? orig_need(self, _cmd) : 0;
}

static id hook_show_top(id self, SEL _cmd)
{
    if (feature_on()) return 0;
    return orig_show_top ? orig_show_top(self, _cmd) : 0;
}

static id hook_setup_top(id self, SEL _cmd)
{
    if (feature_on()) return 0;
    return orig_setup_top ? orig_setup_top(self, _cmd) : 0;
}

static id hook_banner_model(id self, SEL _cmd)
{
    if (feature_on()) return 0;
    return orig_banner_model ? orig_banner_model(self, _cmd) : 0;
}

static void swz(const char *clsname, const char *selname, IMP newimp, IMP *orig)
{
    Class c = CLS(clsname);
    if (!c) return;
    Method m = p_class_getInstanceMethod(c, SELN(selname));
    if (!m) return;
    if (orig && !*orig) *orig = p_method_getImplementation(m);
    p_method_setImplementation(m, newimp);
}

/* ---------- 入口 ---------- */
static void bind_symbols(void)
{
    p_objc_getClass = (id (*)(const char *))dlsym(RTLD_DEFAULT, "objc_getClass");
    p_sel_registerName = (SEL (*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
    p_class_getInstanceMethod = (Method (*)(Class, SEL))dlsym(RTLD_DEFAULT, "class_getInstanceMethod");
    p_method_getImplementation = (IMP (*)(Method))dlsym(RTLD_DEFAULT, "method_getImplementation");
    p_method_setImplementation = (IMP (*)(Method, IMP))dlsym(RTLD_DEFAULT, "method_setImplementation");
    p_class_addMethod = (BOOL (*)(Class, SEL, IMP, const char *))dlsym(RTLD_DEFAULT, "class_addMethod");
    p_objc_allocateClassPair = (Class (*)(Class, const char *, size_t))dlsym(RTLD_DEFAULT, "objc_allocateClassPair");
    p_objc_registerClassPair = (void (*)(Class))dlsym(RTLD_DEFAULT, "objc_registerClassPair");

    void *send = dlsym(RTLD_DEFAULT, "objc_msgSend");
    msg_id = (id (*)(id, SEL, ...))send;
    msg_void = (void (*)(id, SEL, ...))send;
    msg_long = (long (*)(id, SEL, ...))send;
    msg_dbl = (void (*)(id, SEL, double))send;
    p_object_getClass = (Class (*)(id))dlsym(RTLD_DEFAULT, "object_getClass");
}

__attribute__((constructor)) static void qq_msg_top_ad_init(void)
{
    bind_symbols();
    if (!p_objc_getClass || !p_sel_registerName || !msg_id) return;

    swz("QQPushBannerWithQBossManager", "currentConfiguration", (IMP)hook_cc, (IMP *)&orig_cc);
    swz("QQPushBannerWithQBossManager", "hasPushBannerConfiguration", (IMP)hook_has, (IMP *)&orig_has);
    swz("QQPushBannerWithQBossManager", "isAdvertisementPushBannerNeedShow", (IMP)hook_need, (IMP *)&orig_need);
    swz("MsgListNavigationPart", "showTopNaviBannerAdvertisementIfNeeded", (IMP)hook_show_top, (IMP *)&orig_show_top);
    swz("MsgListNavigationPart", "setupTopNaviBannerAdvertisementByQBoss", (IMP)hook_setup_top, (IMP *)&orig_setup_top);
    swz("AdvertisementPushBannerObject", "bannerModel", (IMP)hook_banner_model, (IMP *)&orig_banner_model);

    install_ui_hooks();
    start_watcher();
}
