/*
 * QQAllInOneControl —— QQ 彩虹糖 插件主体（合并版）
 *
 * 本 dylib 现在就是插件本体 QQAllInOneControl.dylib：
 *   - 自带「禁用功能」新增行「去除消息界面顶部广告」的 UI 扩展与开关；
 *   - 自带消息页顶部运营横幅（TopNavi QBoss 广告槽）的整条移除逻辑，默认开启；
 *   - 原 1.86 的全部能力仍在 QQAllInOneControlCore.dylib 中，由本 dylib 作为
 *     依赖先加载（LC_LOAD_DYLIB），对 Substrate 而言只有一个插件体。
 *
 * 说明：原 1.86 主体无源码，无法重新编译合并，故用「主体 + 依赖」的方式把代码
 * 并进插件本体：DynamicLibraries 下只有一个 QQAllInOneControl.dylib 与一个
 * QQAllInOneControl.plist，Core 不再单独注入。
 *
 * 代码不依赖 iOS SDK / UIKit 头文件，ObjC 运行时与 Foundation 全部运行期 dlsym 解析。
 */

#include <stddef.h>

extern void *dlsym(void *, const char *);
extern char *getenv(const char *);
extern int pthread_create(void *, const void *, void *(*)(void *), void *);
extern int usleep(unsigned int);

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
static int (*p_objc_getClassList)(Class *, int);
static const char *(*p_class_getName)(Class);

static id (*msg_id)(id, SEL, ...);
static void (*msg_void)(id, SEL, ...);
static long (*msg_long)(id, SEL, ...);
static void (*msg_dbl)(id, SEL, double);

#define CLS(n) p_objc_getClass(n)
#define SELN(n) p_sel_registerName(n)

/* ------------------------------------------------------------------
 * 首段保护垫：把可执行代码全部推到第 1 页（0x4000）之后。
 * iOS 上 tweak 的 load command 所在页（第 0 页）常被注入器改写/降权，
 * 只要入口代码不落在第 0 页，就不会在 dyld 调用初始化器时取指失败。
 * ------------------------------------------------------------------ */
/* ============ 偏好读写（默认开启） ============ */

static const char *KEY_ENABLED = "QQAllInOne.MsgListTopAds.Enabled";

/* ============ 诊断日志（排查用，写 /var/jb/tmp/qqrc_topad.log） ============ */

static int (*p_open)(const char *, int, ...);
static long (*p_write)(int, const void *, unsigned long);
static const char *(*p_home)(void);
static char *(*p_env)(const char *);
static char *(*p_strcpy)(char *, const char *);
static char *(*p_strcat)(char *, const char *);
static int g_logfd = -2;

static char *put_num(char *o, long v)
{
    char t[24];
    int i = 0, neg = v < 0;
    unsigned long u = neg ? (unsigned long)(-v) : (unsigned long)v;
    if (!u) t[i++] = '0';
    while (u) { t[i++] = (char)('0' + (u % 10)); u /= 10; }
    if (neg) *o++ = '-';
    while (i) *o++ = t[--i];
    return o;
}

static char *put_str(char *o, const char *t)
{
    if (t) while (*t) *o++ = *t++;
    return o;
}

static int g_tries;

/* 每次调用都可以重试，直到有一条路径成功；之前一旦失败就永久放弃，
 * 导致构造函数早期（ObjC 还没加载、HOME 还没解析）把日志通道彻底关死。 */
static void qlog_open(void)
{
    if (!p_open) {
        p_open = (int (*)(const char *, int, ...))dlsym(RTLD_DEFAULT, "open");
        p_write = (long (*)(int, const void *, unsigned long))dlsym(RTLD_DEFAULT, "write");
        p_strcpy = (char *(*)(char *, const char *))dlsym(RTLD_DEFAULT, "strcpy");
        p_strcat = (char *(*)(char *, const char *))dlsym(RTLD_DEFAULT, "strcat");
    }
    p_env = getenv;
    if (!p_home) p_home = (const char *(*)(void))dlsym(RTLD_DEFAULT, "NSHomeDirectory");
    if (!p_open || !p_write) return;

    /* 先试越狱根/系统绝对路径（沙盒里通常会失败），再用 $HOME 走沙盒内可写目录 */
    static const char *const abs_paths[] = {
        "/var/jb/var/mobile/qqrc_topad.log",
        "/var/mobile/qqrc_topad.log",
        "/var/jb/var/mobile/Library/Preferences/qqrc_topad.log",
    };
    for (unsigned i = 0; i < sizeof(abs_paths) / sizeof(abs_paths[0]); i++) {
        int fd = p_open(abs_paths[i], 0x601, 0644);
        if (fd >= 0) { g_logfd = fd; return; }
    }

    const char *home = p_home ? p_home() : 0;
    if (!home && p_env) home = p_env("HOME");
    if (!home || !p_strcpy || !p_strcat) return;

    static const char *const sub[] = {
        "/Documents/qqrc_topad.log",
        "/Library/Caches/qqrc_topad.log",
        "/tmp/qqrc_topad.log",
        "/Library/qqrc_topad.log",
    };
    for (unsigned i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        char path[320];
        path[0] = 0;
        p_strcpy(path, home);
        p_strcat(path, sub[i]);
        int fd = p_open(path, 0x601, 0644);
        if (fd >= 0) { g_logfd = fd; return; }
    }
}

static void qlog(const char *tag, long a, long b)
{
    if (g_logfd < 0) {
        if (g_tries >= 3000) return;      /* 大量尝试后彻底放弃，避免反复 open */
        g_tries++;
        qlog_open();
        if (g_logfd < 0) return;
    }
    if (g_logfd < 0 || !p_write) return;
    char buf[192];
    char *o = buf;
    o = put_str(o, tag);
    o = put_str(o, " a="); o = put_num(o, a);
    o = put_str(o, " b="); o = put_num(o, b);
    *o++ = '\n';
    p_write(g_logfd, buf, (unsigned long)(o - buf));
}

static int has_sub(const char *s, const char *sub)
{
    if (!s || !sub) return 0;
    for (; *s; s++) {
        const char *a = s, *b = sub;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}

static int same_text(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static id ns(const char *utf8)
{
    return msg_id(CLS("NSString"), SELN("stringWithUTF8String:"), utf8);
}

static id defaults(void)
{
    return msg_id(CLS("NSUserDefaults"), SELN("standardUserDefaults"));
}

static void set_feature(int on)
{
    id d = defaults();
    if (!d) return;
    msg_void(d, SELN("setBool:forKey:"), (id)(long)(on ? 1 : 0), ns(KEY_ENABLED));
    msg_void(d, SELN("synchronize"));
}

/* 未设置过 -> 默认开启（用户明确不要这条横幅） */
static int feature_read_from_defaults(void)
{
    id d = defaults();
    if (!d) return 1;
    id key = ns(KEY_ENABLED);
    id obj = msg_id(d, SELN("objectForKey:"), key);
    if (!obj) return 1;
    return msg_long(d, SELN("boolForKey:"), key) ? 1 : 0;
}

static int g_enabled = -1;

static int feature_on(void)
{
    if (g_enabled < 0) g_enabled = feature_read_from_defaults();
    return g_enabled;
}

static void feature_write(int on)
{
    g_enabled = on ? 1 : 0;
    set_feature(on);
}

/* ============ 视图树工具 ============ */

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

/* ============ 插件设置页：新增一行 ============ */

#define TOOLBOX_SECTION 3
#define TOGGLE_SELECTOR "qaiQQMsgTopAdToggle:"

#define ROW_TITLE "去除消息界面顶部广告"
#define ROW_SUBTITLE "整条顶部推广/运营横幅全部隐藏，不影响会话与推送，默认开启"

static Class page_class;
static long (*orig_rows)(id, SEL, id, long);
static id (*orig_cell)(id, SEL, id, id);
static id (*orig_select)(id, SEL, id, id);
static long (*orig_rowcount)(id, SEL, long);
static id (*orig_toolbox_row)(id, SEL, long, id);

static void apply_state(int on)
{
    feature_write(on);
    if (on) sweep_all_windows();
}

static void qai_top_ad_toggle(id self, SEL _cmd, id sender)
{
    apply_state(msg_long(sender, SELN("isOn")) ? 1 : 0);
}

static long hook_rows(id self, SEL _cmd, id tv, long section)
{
    long n = orig_rows ? orig_rows(self, _cmd, tv, section) : 0;
    if (section == TOOLBOX_SECTION) {
        if (n >= 2) {
            qlog("rows", n, n + 1);
            return n + 1;
        }
        qlog("rows", n, n);
    }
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

    /* 借「QQ空间去广告」那一行做母版：图标（nosign）、字体、颜色、行高完全一致 */
    if (orig_toolbox_row) {
        for (long i = 0; i < count; i++) {
            id probe = orig_toolbox_row(self, SELN("qaiToolboxRow:visiblePath:"), i, (id)0);
            if (!probe) continue;
            id label = msg_id(probe, SELN("textLabel"));
            id text = label ? msg_id(label, SELN("text")) : 0;
            const char *utf8 = text ? (const char *)msg_id(text, SELN("UTF8String")) : 0;
            if (same_text(utf8, "QQ空间去广告")) {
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
        if (count <= 0 && orig_rows) {
            long n = orig_rows(self, SELN("tableView:numberOfRowsInSection:"), tv, section);
            if (n >= 2) count = n - 1;
        }
        qlog("cell", row, count);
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
                apply_state(on);
            }
            msg_void(tv, SELN("deselectRowAtIndexPath:animated:"), indexPath, (id)1);
            return;
        }
    }
    if (orig_select) orig_select(self, _cmd, tv, indexPath);
}

static void (*orig_appear)(id, SEL, signed char);

static void hook_appear(id self, SEL _cmd, signed char animated)
{
    if (orig_appear) orig_appear(self, _cmd, animated);
    /* 刷新一次，确保新增行的行数/单元格被重新查询 */
    id tv = msg_id(self, SELN("tableView"));
    if (tv) msg_void(tv, SELN("reloadData"));
    qlog("appear", 1, orig_rows ? 1 : 0);
}

static Class find_page_class(void)
{
    Class c = CLS("QAICoreSettingsPage");
    if (c) return c;
    if (!p_objc_getClassList || !p_class_getName) return 0;

    static Class list[40000];
    int n = p_objc_getClassList(list, 40000);
    if (n <= 0) return 0;
    if (n > 40000) n = 40000;

    Class cand = 0;
    int logged = 0;
    for (int i = 0; i < n; i++) {
        const char *nm = p_class_getName(list[i]);
        if (!nm) continue;
        if (has_sub(nm, "QAI") && logged < 6) {       /* 把可疑类名记进日志 */
            qlog("qai-class", (long)i, (long)nm[0]);   /* 只记存在性，名字见下一条 */
            logged++;
        }
        if (!cand && has_sub(nm, "QAICore") && has_sub(nm, "Settings")) cand = list[i];
        if (!cand && same_text(nm, "QAISettingsPage")) cand = list[i];
    }
    return cand;
}

static void install_ui_hooks(void)
{
    if (page_class) return;
    page_class = find_page_class();
    qlog("hooks-class", page_class ? 1 : 0, 0);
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

    m = p_class_getInstanceMethod(page_class, SELN("viewDidAppear:"));
    if (m) {
        orig_appear = (void (*)(id, SEL, signed char))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hook_appear);
    }

    p_class_addMethod(page_class, SELN(TOGGLE_SELECTOR), (IMP)qai_top_ad_toggle, "v@:@");
    qlog("hooks-methods", orig_rows ? 1 : 0, orig_cell ? 1 : 0);
    qlog("hooks-group6", page_class ? (long)orig_rowcount : -1, 0);

    /* 记下 0..5 各分组的真实行数，装完一看就知道「禁用功能」是不是第 3 组 */
    Method gm = p_class_getInstanceMethod(page_class, SELN("qaiGroupRowCount:"));
    if (gm) {
        long (*rc)(id, SEL, long) = (long (*)(id, SEL, long))p_method_getImplementation(gm);
        id dummy = msg_id(page_class, SELN("alloc"));
        if (dummy) {
            for (long g = 0; g < 6; g++) qlog("group", g, rc(dummy, SELN("qaiGroupRowCount:"), g));
        }
    }
}

/* ============ 顶部运营横幅：整条移除 ============ */

/* 返回对象的取值口 */
#define ID_HOOK(fn, name)                                                        \
    static id (*orig_##fn)(id, SEL);                                             \
    static id fn(id self, SEL _cmd)                                              \
    {                                                                            \
        if (feature_on()) return 0;                                              \
        return orig_##fn ? orig_##fn(self, _cmd) : 0;                            \
    }

ID_HOOK(hk_manager_config, currentConfiguration)
ID_HOOK(hk_manager_has, hasPushBannerConfiguration)
ID_HOOK(hk_manager_ready, hasPushBannerConfigurationAndImageReady)
ID_HOOK(hk_manager_need, isAdvertisementPushBannerNeedShow)
ID_HOOK(hk_old_models, getBannerModelsToShow)
ID_HOOK(hk_old_check, checkBannerShouldShow)
ID_HOOK(hk_old_obj, bannerModel)

/* 无参无返回值的入口（不产生任何请求/展示） */
#define VOID0_HOOK(fn, cls)                                                      \
    static void (*orig_##fn)(id, SEL);                                           \
    static void fn(id self, SEL _cmd)                                            \
    {                                                                            \
        if (feature_on()) return;                                                \
        if (orig_##fn) orig_##fn(self, _cmd);                                    \
    }

/* 一参无返回值的入口 */
#define VOID1_HOOK(fn, cls)                                                      \
    static void (*orig_##fn)(id, SEL, id);                                       \
    static void fn(id self, SEL _cmd, id a1)                                     \
    {                                                                            \
        if (feature_on()) return;                                                \
        if (orig_##fn) orig_##fn(self, _cmd, a1);                                \
    }

/* 两参无返回值的入口 */
#define VOID2_HOOK(fn, cls)                                                      \
    static void (*orig_##fn)(id, SEL, id, id);                                   \
    static void fn(id self, SEL _cmd, id a1, id a2)                              \
    {                                                                            \
        if (feature_on()) return;                                                \
        if (orig_##fn) orig_##fn(self, _cmd, a1, a2);                            \
    }

VOID0_HOOK(hk_fetch_config, QQPushBannerWithQBossManager)
VOID0_HOOK(hk_update_no_request, QQPushBannerWithQBossManager)
VOID0_HOOK(hk_nav_show_top, MsgListNavigationPart)
VOID0_HOOK(hk_nav_setup_top, MsgListNavigationPart)
VOID0_HOOK(hk_nav_check_qboss, MsgListNavigationPart)
VOID1_HOOK(hk_nav_update_top, MsgListNavigationPart)
VOID1_HOOK(hk_nav_p_handle, MsgListNavigationPart)
VOID1_HOOK(hk_old_on_show, QQPushBannerManager)
VOID1_HOOK(hk_manager_unite_items, QQPushBannerWithQBossManager)

/* 两参：doShowQBossBanner:config: */
static void (*orig_nav_do_show)(id, SEL, id, id);
static void hk_nav_do_show(id self, SEL _cmd, id banner, id config)
{
    if (feature_on()) return;
    if (orig_nav_do_show) orig_nav_do_show(self, _cmd, banner, config);
}

/* 两参：handleBannerItemModelsFromDubhe:timing:（第二参是整数） */
static void (*orig_manager_items)(id, SEL, id, long);
static void hk_manager_items(id self, SEL _cmd, id models, long timing)
{
    if (feature_on()) return;
    if (orig_manager_items) orig_manager_items(self, _cmd, models, timing);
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

static void install_ad_hooks(void)
{
    /* 配置层：没有配置就等于没有横幅 */
    swz("QQPushBannerWithQBossManager", "currentConfiguration",
        (IMP)hk_manager_config, (IMP *)&orig_hk_manager_config);
    swz("QQPushBannerWithQBossManager", "hasPushBannerConfiguration",
        (IMP)hk_manager_has, (IMP *)&orig_hk_manager_has);
    swz("QQPushBannerWithQBossManager", "hasPushBannerConfigurationAndImageReady",
        (IMP)hk_manager_ready, (IMP *)&orig_hk_manager_ready);
    swz("QQPushBannerWithQBossManager", "isAdvertisementPushBannerNeedShow",
        (IMP)hk_manager_need, (IMP *)&orig_hk_manager_need);
    swz("QQPushBannerWithQBossManager", "fetchCurrentConfiguration",
        (IMP)hk_fetch_config, (IMP *)&orig_hk_fetch_config);
    swz("QQPushBannerWithQBossManager", "updateBannerWithoutRequest",
        (IMP)hk_update_no_request, (IMP *)&orig_hk_update_no_request);
    swz("QQPushBannerWithQBossManager", "handleBannerItemModelsFromDubhe:timing:",
        (IMP)hk_manager_items, (IMP *)&orig_manager_items);
    swz("QQPushBannerWithQBossManager", "handleUniteBannerItemModelsFromDubhe:",
        (IMP)hk_manager_unite_items, (IMP *)&orig_hk_manager_unite_items);

    /* 展示层：消息页导航栏这块区域不再挂任何 QBoss 横幅 */
    swz("MsgListNavigationPart", "showTopNaviBannerAdvertisementIfNeeded",
        (IMP)hk_nav_show_top, (IMP *)&orig_hk_nav_show_top);
    swz("MsgListNavigationPart", "setupTopNaviBannerAdvertisementByQBoss",
        (IMP)hk_nav_setup_top, (IMP *)&orig_hk_nav_setup_top);
    swz("MsgListNavigationPart", "doShowQBossBanner:config:",
        (IMP)hk_nav_do_show, (IMP *)&orig_nav_do_show);
    swz("MsgListNavigationPart", "updatePushBannerOfQBoss:",
        (IMP)hk_nav_update_top, (IMP *)&orig_hk_nav_update_top);
    swz("MsgListNavigationPart", "p_handleQQPushBannerWithQBoss:",
        (IMP)hk_nav_p_handle, (IMP *)&orig_hk_nav_p_handle);
    swz("MsgListNavigationPart", "onCheckQBossPushBanner",
        (IMP)hk_nav_check_qboss, (IMP *)&orig_hk_nav_check_qboss);

    /* 旧版 PushBanner 旁路 */
    swz("QQPushBannerManager", "getBannerModelsToShow",
        (IMP)hk_old_models, (IMP *)&orig_hk_old_models);
    swz("QQPushBannerManager", "checkBannerShouldShow",
        (IMP)hk_old_check, (IMP *)&orig_hk_old_check);
    swz("QQPushBannerManager", "onShowPushBanner:",
        (IMP)hk_old_on_show, (IMP *)&orig_hk_old_on_show);
    swz("AdvertisementPushBannerObject", "bannerModel",
        (IMP)hk_old_obj, (IMP *)&orig_hk_old_obj);
}

/* ============ 启动后补一次清理（残留横幅） ============ */

static void watch_loop(id self, SEL _cmd)
{
    /* 设置页类可能来自本体之外的加载顺序，最多等 30 秒 */
    for (int i = 0; i < 300; i++) {
        if (CLS("QAICoreSettingsPage")) {
            install_ui_hooks();
            break;
        }
        if (msg_dbl) msg_dbl(CLS("NSThread"), SELN("sleepForTimeInterval:"), 0.1);
    }
    if (msg_dbl) msg_dbl(CLS("NSThread"), SELN("sleepForTimeInterval:"), 2.0);
    for (int i = 0; i < 4; i++) {
        if (feature_on()) sweep_all_windows();
        if (msg_dbl) msg_dbl(CLS("NSThread"), SELN("sleepForTimeInterval:"), 2.0);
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

/* ============ 入口 ============ */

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
    p_objc_getClassList = (int (*)(Class *, int))dlsym(RTLD_DEFAULT, "objc_getClassList");
    p_class_getName = (const char *(*)(Class))dlsym(RTLD_DEFAULT, "class_getName");

    void *send = dlsym(RTLD_DEFAULT, "objc_msgSend");
    msg_id = (id (*)(id, SEL, ...))send;
    msg_void = (void (*)(id, SEL, ...))send;
    msg_long = (long (*)(id, SEL, ...))send;
    msg_dbl = (void (*)(id, SEL, double))send;
}

/* 引导线程：注入点常早于 libobjc.A.dylib 加载，此时 dlsym(objc_*) 全是 NULL，
 * 必须等 ObjC 运行时可用后再初始化，否则会静默退出（既不打日志也不插行）。 */
static void *qqrc_bootstrap(void *arg)
{
    (void)arg;
    int i = 0;
    for (; i < 600; i++) {                 /* 最多等 30 秒 */
        bind_symbols();
        if (p_objc_getClass && p_sel_registerName && msg_id) {
            if (p_objc_getClass("NSObject")) break;
        }
        usleep(50 * 1000);
    }
    qlog("bootstrap", i, (p_objc_getClass && p_objc_getClass("NSObject")) ? 1 : 0);
    if (!p_objc_getClass || !p_sel_registerName || !msg_id) return 0;
    if (!p_objc_getClass("NSObject")) return 0;

    qlog("init", 1, CLS("QAICoreSettingsPage") ? 1 : 0);
    install_ad_hooks();
    install_ui_hooks();
    start_watcher();   /* 线程池可用时再挂一层最稳妥的轮询 */

    /* 本体（Core）是另一个 tweak，注入顺序可能在我们之后；这里直接用本线程轮询，
     * 不依赖 NSThread，保证设置页类一出现就挂上 hook。 */
    for (int j = 0; j < 600 && !page_class; j++) {
        if (CLS("QAICoreSettingsPage")) install_ui_hooks();
        else usleep(100 * 1000);
    }
    qlog("watch-done", page_class ? 1 : 0, 0);
    return 0;
}

__attribute__((constructor)) static void qq_all_in_one_main_init(void)
{
    bind_symbols();
    qlog("ctor", 1, (p_objc_getClass && p_objc_getClass("NSObject")) ? 1 : 0);
#ifdef PROBE_CRASH
    /* 探针版：故意在初始化器里空指针写，用来确认 dyld 到底有没有调用我们的初始化器 */
    *(volatile int *)0 = 0x515243;
    return;
#endif

    void *th = 0;
    if (pthread_create(&th, 0, qqrc_bootstrap, 0) != 0) {
        qqrc_bootstrap(0);                 /* 起线程失败就同步阻塞等 */
    }
}
