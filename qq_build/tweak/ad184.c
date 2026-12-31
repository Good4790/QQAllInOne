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
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <string.h>
#include <time.h>


typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef void *Method;
typedef void *IMP;
typedef signed char BOOL;
typedef long NSInteger;
typedef unsigned long NSUInteger;

/* 直接链接 libobjc（Makefile 已 -lobjc）与 libSystem，不在运行期 dlsym：
 * roothide 会 hook dlsym/dlopen，运行期解析在沙盒里有失败风险，链接期解析由 dyld 保证。 */
extern id objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern Method class_getInstanceMethod(Class, SEL);
extern IMP method_getImplementation(Method);
extern IMP method_setImplementation(Method, IMP);
extern BOOL class_addMethod(Class, SEL, IMP, const char *);
extern Class objc_allocateClassPair(Class, const char *, size_t);
extern void objc_registerClassPair(Class);
extern int objc_getClassList(Class *, int);
extern const char *class_getName(Class);
extern id objc_msgSend(id, SEL, ...);
typedef void *Ivar;
extern Ivar *class_copyIvarList(Class, unsigned int *);
extern const char *ivar_getName(Ivar);
extern const char *ivar_getTypeEncoding(Ivar);
extern id object_getIvar(id, Ivar);
extern Class object_getClass(id);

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

/* 强类型 objc_msgSend 包装：绝不能用 `id(*)(id,SEL,...)` 这种可变参数原型去发消息。
 * 本机 clang 11 对 arm64 的可变参数按"栈传参"生成，而 iOS 16 的 objc_msgSend 按寄存器
 * 取参，于是第三参数开始全错位（NSThread 的 PAC trap、stringWithUTF8String: 里 strlen
 * 读到 isa 指针，都是这个原因）。改用固定原型后参数走 x0/x1/x2…，与系统一致。 */
static id send0(id r, SEL s)
{ return ((id (*)(id, SEL))objc_msgSend)(r, s); }

static long send0_l(id r, SEL s)
{ return ((long (*)(id, SEL))objc_msgSend)(r, s); }

static void send0_v(id r, SEL s)
{ ((void (*)(id, SEL))objc_msgSend)(r, s); }

static id send1(id r, SEL s, id a)
{ return ((id (*)(id, SEL, id))objc_msgSend)(r, s, a); }

static id send1s(id r, SEL s, const char *a)
{ return ((id (*)(id, SEL, const char *))objc_msgSend)(r, s, a); }

static void send1_v(id r, SEL s, id a)
{ ((void (*)(id, SEL, id))objc_msgSend)(r, s, a); }

static signed char send1_b(id r, SEL s, id a)
{ return ((signed char (*)(id, SEL, id))objc_msgSend)(r, s, a); }

static id send2(id r, SEL s, id a, id b)
{ return ((id (*)(id, SEL, id, id))objc_msgSend)(r, s, a, b); }

static void send2_v(id r, SEL s, id a, id b)
{ ((void (*)(id, SEL, id, id))objc_msgSend)(r, s, a, b); }

static void send3_d(id r, SEL s, id a, id b, double c)
{
    ((void (*)(id, SEL, id, id, double))objc_msgSend)(r, s, a, b, c);
}

static void send3_v(id r, SEL s, id a, id b, unsigned long c)
{ ((void (*)(id, SEL, id, id, unsigned long))objc_msgSend)(r, s, a, b, c); }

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

/* 同时往多条候选路径写：运行中的容器 UUID 与 postinst 扫描到的不一定相同，
 * 只要有一条落在用户正在看的位置就能读到内容；每条日志首行记录实际生效路径。 */
#define QLOG_MAXFD 10
static int g_fds[QLOG_MAXFD];
static char g_paths[QLOG_MAXFD][288];
static int g_nfds;
static int g_tries;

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
    *o = 0;
    return o;
}

static char *q_cat(char *o, const char *s)
{
    while (*o) o++;
    return put_str(o, s);
}

static int q_same(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

/* v1.113：全部走链接期符号（open/write 来自 libSystem），不再 dlsym。 */
static void qlog_add(const char *path)
{
    if (!path || !*path || g_nfds >= QLOG_MAXFD) return;
    for (int i = 0; i < g_nfds; i++) if (q_same(g_paths[i], path)) return;
    int fd = open(path, 0x601, 0644);           /* O_WRONLY|O_CREAT|O_TRUNC */
    if (fd < 0) return;
    int i = g_nfds++;
    g_fds[i] = fd;
    put_str(g_paths[i], path);
    char buf[320];
    char *o = put_str(buf, "path=");
    o = put_str(o, path);
    *o++ = '\n';
    write(fd, buf, (unsigned long)(o - buf));
}

static void qlog_open(void)
{
    qlog_add("/var/jb/var/mobile/qqrc_topad.log");
    qlog_add("/var/mobile/qqrc_topad.log");
    qlog_add("/var/jb/tmp/qqrc_topad.log");

    const char *tmpd = getenv("TMPDIR");
    const char *home = getenv("HOME");
    if (tmpd && *tmpd) {
        char path[288];
        put_str(path, tmpd);
        q_cat(path, "/qqrc_topad.log");
        qlog_add(path);
    }
    if (home && *home) {
        static const char *const sub[] = {
            "/Documents/qqrc_topad.log",
            "/tmp/qqrc_topad.log",
            "/Library/Caches/qqrc_topad.log",
            "/Library/qqrc_topad.log",
            "/qqrc_topad.log",
        };
        for (unsigned i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
            char path[288];
            put_str(path, home);
            q_cat(path, sub[i]);
            qlog_add(path);
        }
    }
}

static void qlog(const char *tag, long a, long b)
{
    if (g_nfds == 0) {
        if (g_tries >= 3000) return;
        g_tries++;
        qlog_open();
        if (g_nfds == 0) return;
    }
    char buf[192];
    char *o = buf;
    o = put_str(o, tag);
    o = put_str(o, " a="); o = put_num(o, a);
    o = put_str(o, " b="); o = put_num(o, b);
    *o++ = '\n';
    for (int i = 0; i < g_nfds; i++) write(g_fds[i], buf, (unsigned long)(o - buf));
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
    return send1s(CLS("NSString"), SELN("stringWithUTF8String:"), utf8);
}

static double mono_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}
static const char *cls_name(id v)
{
    if (!v) return "";
    Class c = object_getClass(v);
    if (!c || !p_class_getName) return "";
    const char *n = p_class_getName(c);
    return n ? n : "";
}
static int has_str(const char *h, const char *n)
{
    return h && n && strstr(h, n) != 0;
}
static int is_setting_name(const char *cn)
{
    return cn && (has_str(cn, "Setting") || has_str(cn, "Setup"));
}
static id keep(id c)
{
    if (c) send0(c, SELN("retain"));
    return c;
}
static int responds(id o, const char *selname)
{
    if (!o) return 0;
    signed char ok = ((signed char (*)(id, SEL, SEL))objc_msgSend)(
        o, SELN("respondsToSelector:"), SELN(selname));
    return ok != 0;
}
static void qrc_reset_drawer(void);

static id defaults(void)
{
    return send0(CLS("NSUserDefaults"), SELN("standardUserDefaults"));
}

static void set_feature(int on)
{
    id d = defaults();
    if (!d) return;
    send2_v(d, SELN("setBool:forKey:"), (id)(long)(on ? 1 : 0), ns(KEY_ENABLED));
    send0_v(d, SELN("synchronize"));
}

/* 未设置过 -> 默认开启（用户明确不要这条横幅） */
static int feature_read_from_defaults(void)
{
    id d = defaults();
    if (!d) return 1;
    id key = ns(KEY_ENABLED);
    id obj = send1(d, SELN("objectForKey:"), key);
    if (!obj) return 1;
    return send1_b(d, SELN("boolForKey:"), key) ? 1 : 0;
}

static double g_hot0;
static void hot_begin(void) { g_hot0 = mono_now(); }
static void hot_end(const char *tag, long code)
{
    if (g_hot0 <= 0) return;
    double d = mono_now() - g_hot0;
    if (d > 0.025) qlog(tag, (long)(d * 1000), code);
    g_hot0 = 0;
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
static int is_kind(id obj, const char *cls)
{
    Class c = CLS(cls);
    if (!obj || !c) return 0;
    return send1_b(obj, SELN("isKindOfClass:"), (id)c) ? 1 : 0;
}

static void sweep_banner_views(id view)
{
    if (!view) return;

    if (is_kind(view, "QQPushBannerView_Advertisement")) {
        id delegate = send0(view, SELN("pushBannerDelegate"));
        if (delegate && send1_b(delegate, SELN("respondsToSelector:"),
                                 SELN("removeTopNaviBannerAdvertisementByQBoss"))) {
            send0_v(delegate, SELN("removeTopNaviBannerAdvertisementByQBoss"));
        }
        send1_v(view, SELN("setHidden:"), (id)1);
        send0_v(view, SELN("removeFromSuperview"));
        return;
    }

    id subs = send0(view, SELN("subviews"));
    if (!subs) return;
    long n = send0_l(subs, SELN("count"));
    for (long i = 0; i < n; i++) {
        sweep_banner_views(send1(subs, SELN("objectAtIndex:"), (id)i));
    }
}

static void sweep_all_windows(void)
{
    id app = send0(CLS("UIApplication"), SELN("sharedApplication"));
    if (!app) return;
    id windows = send0(app, SELN("windows"));
    if (!windows) return;
    long n = send0_l(windows, SELN("count"));
    for (long i = 0; i < n; i++) {
        sweep_banner_views(send1(windows, SELN("objectAtIndex:"), (id)i));
    }
}

/* ============ 空间相册：底部广告横幅/推荐容器 ============
 * 类名取自 QQ 9.3.78 类表；运行时只对真正的 UIView 子类动手，
 * Part/模型类命中时跳过，避免对非视图调用 removeFromSuperview 崩溃。 */
static int qz_ads_on(void);
static const char *QZ_ALBUM_AD_CLS[] = {
    "QZAlbumDetailBottomAdView",
    "QZAlbumDetailBottomBaseAdView",
    "QZPersonalAlbumListBottomADPart",
    "QZGroupAlbumDetailBottomBannerAdPart",
    "QZGroupAlbumHomeBottomBannerAdPart",
    "QZGroupAlbumFloatingBannerAdPart",
    "QZBottomBannerAdBasePart",
    "QZoneBannerAdView",
    "QZoneDetailBottomAdView",
    "QZoneDetailBaseAdView",
    "QZRecommendAlbumGDTView",
    "QZRecommendAlbumGDTBottomNineGridAdView",
    "QZRecommendAlbumGDTBottomVerticalAdView",
    "QZGroupFeedDetailBottomAdCell",
    "QZVideoLayerBottomAdBarView",
    "QZFeedDetailBottomBannerAdPart",
    NULL
};

static int qz_album_ad_cls(const char *cn)
{
    if (!cn) return 0;
    for (int i = 0; QZ_ALBUM_AD_CLS[i]; i++)
        if (same_text(cn, QZ_ALBUM_AD_CLS[i])) return 1;
    return 0;
}

static void sweep_album_ad_views(id view)
{
    if (!view) return;
    const char *cn = cls_name(view);
    if (qz_album_ad_cls(cn) && is_kind(view, "UIView")) {
        send1_v(view, SELN("setHidden:"), (id)1);
        send0_v(view, SELN("removeFromSuperview"));
        return;
    }
    id subs = send0(view, SELN("subviews"));
    if (!subs) return;
    long n = send0_l(subs, SELN("count"));
    for (long i = 0; i < n; i++) {
        sweep_album_ad_views(send1(subs, SELN("objectAtIndex:"), (id)i));
    }
}

static void sweep_album_ad_windows(void)
{
    if (!qz_ads_on()) return;
    id app = send0(CLS("UIApplication"), SELN("sharedApplication"));
    if (!app) return;
    id windows = send0(app, SELN("windows"));
    if (!windows) return;
    long n = send0_l(windows, SELN("count"));
    for (long i = 0; i < n; i++) {
        sweep_album_ad_views(send1(windows, SELN("objectAtIndex:"), (id)i));
    }
}
/* ============ 插件设置页：新增一行 ============ */

#define TOOLBOX_SECTION 3
#define TOGGLE_SELECTOR "qaiQQMsgTopAdToggle:"

/* 三行开关：1=消息页顶部广告（已有）2=会员中心入口 3=免流量入口 */
typedef struct {
    const char *title;
    const char *subtitle;
    const char *key;
    const char *sel;
} qrc_row_t;

static const char *KEY_VIPCENTER = "QQAllInOne.HideVipCenter.Enabled";
static const char *KEY_FREETRAFFIC = "QQAllInOne.HideFreeTraffic.Enabled";
static const char *KEY_DRESS = "QQAllInOne.HideDressEntrance.Enabled";

static int kv_read(const char *key)
{
    id d = defaults();
    if (!d) return 1;
    id k = ns(key);
    id obj = send1(d, SELN("objectForKey:"), k);
    if (!obj) return 1;                       /* 没设置过 -> 默认已屏蔽 */
    return send1_b(d, SELN("boolForKey:"), k) ? 1 : 0;
}

static void kv_write(const char *key, int on)
{
    id d = defaults();
    if (!d) return;
    send2_v(d, SELN("setBool:forKey:"), (id)(long)(on ? 1 : 0), ns(key));
    send0_v(d, SELN("synchronize"));
}

static int g_vipcenter = -1;
static int g_freetr = -1;
static int g_dress = -1;

static int vipcenter_on(void)
{
    if (g_vipcenter < 0) g_vipcenter = kv_read(KEY_VIPCENTER);
    return g_vipcenter;
}

static int freetr_on(void)
{
    if (g_freetr < 0) g_freetr = kv_read(KEY_FREETRAFFIC);
    return g_freetr;
}

static int dress_on(void)
{
    if (g_dress < 0) g_dress = kv_read(KEY_DRESS);
    return g_dress;
}

#define QRC_ROW_COUNT 4

static const qrc_row_t ROWS[QRC_ROW_COUNT] = {
    { "去除消息界面顶部广告",
      "整条顶部推广/运营横幅全部隐藏，不影响会话与推送，默认开启",
      "QQAllInOne.MsgListTopAds.Enabled", "qaiQQMsgTopAdToggle:" },
    { "屏蔽会员中心入口",
      "设置页不再出现「会员中心」，黄钻与会员权益不受影响",
      "QQAllInOne.HideVipCenter.Enabled", "qaiHideVipCenterToggle:" },
    { "屏蔽免流量入口",
      "设置页不再出现「免流量」，已订购流量包照常生效",
      "QQAllInOne.HideFreeTraffic.Enabled", "qaiHideFreeTrafficToggle:" },
    { "屏蔽个性装扮入口",
      "我的页不再出现「个性装扮」，装扮与 QQ 秀不受影响",
      "QQAllInOne.HideDressEntrance.Enabled", "qaiHideDressEntranceToggle:" },
};

static int row_on(int idx)                     /* idx: 1..4 */
{
    if (idx == 1) return feature_on();
    if (idx == 2) return vipcenter_on();
    if (idx == 3) return freetr_on();
    if (idx == 4) return dress_on();
    return 0;
}

static void row_write(int idx, int on)
{
    if (idx == 1) {
        feature_write(on);
        if (on) sweep_all_windows();
    } else if (idx == 2) {
        g_vipcenter = on ? 1 : 0;
        qrc_reset_drawer();
        kv_write(KEY_VIPCENTER, on);
    } else if (idx == 3) {
        g_freetr = on ? 1 : 0;
        qrc_reset_drawer();
        kv_write(KEY_FREETRAFFIC, on);
    } else if (idx == 4) {
        g_dress = on ? 1 : 0;
        qrc_reset_drawer();
        kv_write(KEY_DRESS, on);
    }
    qlog("row-set", idx, on);
}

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

/* 由 load.m 里的 QRCToggleTarget 调用（真实 ObjC 方法，IMP 由编译器签名） */
void qrc_toggle_from_switch(id sender)
{
    apply_state(send0_l(sender, SELN("isOn")) ? 1 : 0);
}

/* 第 2、3 行开关的回调 */
void qrc_toggle_row(id sender, int idx)
{
    row_write(idx, send0_l(sender, SELN("isOn")) ? 1 : 0);
}

/* 取开关的 target 单例（类定义在 load.m，objc_getClass 直接找得到） */
id qrc_toggle_target(void)
{
    Class c = p_objc_getClass ? p_objc_getClass("QRCToggleTarget") : 0;
    if (!c) return 0;
    return send0((id)c, SELN("shared"));
}

static long (*orig_group_count)(id, SEL, long);

/* 行数只加在 Core 自己的模型函数上：qaiGroupRowCount: 返回「内容行数」，
 * tableView:numberOfRowsInSection: 会在它基础上 +1（Core 的另一行）。
 * 这里 +1 后，UIKit 看到的行数与 Core 的模型完全一致，批量更新不再抛异常。 */
static long hook_group_count(id self, SEL _cmd, long section)
{
    long n = orig_group_count ? orig_group_count(self, _cmd, section) : 0;
    if (section == TOOLBOX_SECTION) {
        qlog("gcount", n, n + QRC_ROW_COUNT);
        return n + QRC_ROW_COUNT;
    }
    return n;
}

static long base_row_count(id self)
{
    /* 必须走「未 hook 的原始实现」，否则就是我们自己 +1 之后的数，行号会整体错一位 */
    if (orig_group_count) return orig_group_count(self, SELN("qaiGroupRowCount:"), TOOLBOX_SECTION);
    if (!orig_rowcount) {
        Method m = p_class_getInstanceMethod(page_class, SELN("qaiGroupRowCount:"));
        if (m) orig_rowcount = (long (*)(id, SEL, long))p_method_getImplementation(m);
        if (orig_rowcount == (long (*)(id, SEL, long))hook_group_count) orig_rowcount = 0;
    }
    if (!orig_rowcount) return 0;
    return orig_rowcount(self, SELN("qaiGroupRowCount:"), TOOLBOX_SECTION);
}

static id build_row(id self, int idx)
{
    if (idx < 1) idx = 1;
    if (idx > QRC_ROW_COUNT) idx = QRC_ROW_COUNT;
    const qrc_row_t *cfg = &ROWS[idx - 1];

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
            id label = send0(probe, SELN("textLabel"));
            id text = label ? send0(label, SELN("text")) : 0;
            const char *utf8 = text ? (const char *)send0(text, SELN("UTF8String")) : 0;
            if (same_text(utf8, "QQ空间去广告")) {
                cell = probe;
                break;
            }
        }
        if (!cell) cell = orig_toolbox_row(self, SELN("qaiToolboxRow:visiblePath:"), 0, (id)0);
    }

    if (!cell) {
        Class cellCls = CLS("UITableViewCell");
        cell = send2(send0(cellCls, SELN("alloc")),
                      SELN("initWithStyle:reuseIdentifier:"), (id)1, 0);
        id img = send1(CLS("UIImage"), SELN("systemImageNamed:"), ns("nosign"));
        id iv = send0(cell, SELN("imageView"));
        if (img && iv) send1_v(iv, SELN("setImage:"), img);
    }

    id title = send0(cell, SELN("textLabel"));
    if (title) send1_v(title, SELN("setText:"), ns(cfg->title));
    id detail = send0(cell, SELN("detailTextLabel"));
    if (detail) send1_v(detail, SELN("setText:"), ns(cfg->subtitle));
    send1_v(cell, SELN("setSelectionStyle:"), (id)0);

    id sw = send0(send0(CLS("UISwitch"), SELN("alloc")), SELN("init"));
    if (sw) {
        send1_v(sw, SELN("setOn:"), (id)(long)row_on(idx));
        id target = qrc_toggle_target();
        if (target) {
            send3_v(sw, SELN("addTarget:action:forControlEvents:"),
                     target, (id)SELN(cfg->sel), 4096 /* UIControlEventValueChanged */);
        }
        send1_v(cell, SELN("setAccessoryView:"), sw);
    }
    return cell;
}

static id hook_cell(id self, SEL _cmd, id tv, id indexPath)
{
    long section = send0_l(indexPath, SELN("section"));
    long row = send0_l(indexPath, SELN("row"));
    if (section == TOOLBOX_SECTION) {
        long count = base_row_count(self);
        if (count <= 0 && orig_rows) {
            long n = orig_rows(self, SELN("tableView:numberOfRowsInSection:"), tv, section);
            if (n >= 2) count = n - 1;
        }
        long off = row - count;
        qlog("cell", row, count);
        if (count > 0 && off >= 1 && off <= QRC_ROW_COUNT) return build_row(self, (int)off);
    }
    return orig_cell ? orig_cell(self, _cmd, tv, indexPath) : 0;
}

static void hook_select(id self, SEL _cmd, id tv, id indexPath)
{
    long section = send0_l(indexPath, SELN("section"));
    long row = send0_l(indexPath, SELN("row"));
    if (section == TOOLBOX_SECTION) {
        long count = base_row_count(self);
        long off = row - count;
        if (count > 0 && off >= 1 && off <= QRC_ROW_COUNT) {
            id cell = send1(tv, SELN("cellForRowAtIndexPath:"), indexPath);
            id sw = cell ? send0(cell, SELN("accessoryView")) : 0;
            if (sw && is_kind(sw, "UISwitch")) {
                int on = send0_l(sw, SELN("isOn")) ? 0 : 1;
                send2_v(sw, SELN("setOn:animated:"), (id)(long)on, (id)1);
                row_write((int)off, on);
            }
            send2_v(tv, SELN("deselectRowAtIndexPath:animated:"), indexPath, (id)1);
            return;
        }
    }
    if (orig_select) orig_select(self, _cmd, tv, indexPath);
}

/* 行高：我们自己那三行不回原实现，避免 Core 用它自己的数组索引越界 */
static double (*orig_height)(id, SEL, id, id);

static double hk_height(id self, SEL _cmd, id tv, id indexPath)
{
    long section = send0_l(indexPath, SELN("section"));
    long row = send0_l(indexPath, SELN("row"));
    if (section == TOOLBOX_SECTION) {
        long count = base_row_count(self);
        long off = row - count;
        if (count > 0 && off >= 1 && off <= QRC_ROW_COUNT) return 60.0;
    }
    return orig_height ? orig_height(self, _cmd, tv, indexPath) : 44.0;
}

static void (*orig_appear)(id, SEL, signed char);

static void hook_appear(id self, SEL _cmd, signed char animated)
{
    if (orig_appear) orig_appear(self, _cmd, animated);
    /* 刷新一次，确保新增行的行数/单元格被重新查询 */
    id tv = send0(self, SELN("tableView"));
    if (tv) send0_v(tv, SELN("reloadData"));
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

    /* 关键：Core 自己的 tableView:numberOfRowsInSection: 就是
     *     qaiGroupRowCount:(section) ? qaiGroupRowCount(section) + 1 : 0
     *（二进制 0x107c9c 处反汇编可见 +1）。所以绝不能再去 hook numberOfRowsInSection
     * 加一行，否则数据源比 Core 的模型多一行，Core 一 performBatchUpdates 就抛
     * "Invalid Number Of Rows In Section"，整页卡死被看门狗杀掉。
     * 正确做法是把行数加在模型函数 qaiGroupRowCount: 上，Core 和 UIKit 就始终一致。 */
    m = p_class_getInstanceMethod(page_class, SELN("tableView:numberOfRowsInSection:"));
    if (m) orig_rows = (long (*)(id, SEL, id, long))p_method_getImplementation(m);

    m = p_class_getInstanceMethod(page_class, SELN("qaiGroupRowCount:"));
    if (m) {
        orig_group_count = (long (*)(id, SEL, long))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hook_group_count);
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

    m = p_class_getInstanceMethod(page_class, SELN("tableView:heightForRowAtIndexPath:"));
    if (m) {
        orig_height = (double (*)(id, SEL, id, id))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hk_height);
    }

    m = p_class_getInstanceMethod(page_class, SELN("viewDidAppear:"));
    if (m) {
        orig_appear = (void (*)(id, SEL, signed char))p_method_getImplementation(m);
        p_method_setImplementation(m, (IMP)hook_appear);
    }

    /* 开关的 target/action 不再给 page_class 运行期 addMethod（arm64e 上裸 C IMP
     * 被 objc_msgSend 走 PAC 校验会 trap），改用 load.m 里真实编译出来的
     * QRCToggleTarget -qaiQQMsgTopAdToggle: 方法。 */
    qlog("hooks-methods", orig_rows ? 1 : 0, orig_cell ? 1 : 0);
    qlog("hooks-group6", page_class ? (long)orig_rowcount : -1, 0);

    /* 记下 0..5 各分组的真实行数，装完一看就知道「禁用功能」是不是第 3 组 */
    Method gm = p_class_getInstanceMethod(page_class, SELN("qaiGroupRowCount:"));
    if (gm) {
        long (*rc)(id, SEL, long) = (long (*)(id, SEL, long))p_method_getImplementation(gm);
        id dummy = send0(page_class, SELN("alloc"));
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

/* 返回 BOOL 的判断口：绝对不能沿用 id 原型。
 * BOOL YES 在 x0 里就是 1，被当成对象返回后，调用方 objc_retain(0x1) 必崩
 * （12:05 那次 EXC_BAD_ACCESS at 0x1 就是这个）。 */
#define BOOL_HOOK(fn)                                                            \
    static signed char (*orig_##fn)(id, SEL);                                    \
    static signed char fn(id self, SEL _cmd)                                     \
    {                                                                            \
        if (feature_on()) return 0;                                              \
        return orig_##fn ? orig_##fn(self, _cmd) : 0;                            \
    }

ID_HOOK(hk_manager_config, currentConfiguration)
BOOL_HOOK(hk_manager_has)
BOOL_HOOK(hk_manager_ready)
BOOL_HOOK(hk_manager_need)
ID_HOOK(hk_old_models, getBannerModelsToShow)
BOOL_HOOK(hk_old_check)
ID_HOOK(hk_old_obj, bannerModel)

/* 入口类 hook：一律声明成返回 long 并显式 return 0。
 * 这些方法的真实返回类型可能是 void / BOOL / id，我们不去逐一确认：
 * 统一把 x0 置 0 —— void 被忽略、BOOL 得 NO、id 得 nil，三种情况都安全。
 * 之前声明成 void 时 x0 是调用前的残留值，QQ 把 1 当对象 retain 就会崩。 */
#define VOID0_HOOK(fn, cls)                                                      \
    static void (*orig_##fn)(id, SEL);                                           \
    static long fn(id self, SEL _cmd)                                            \
    {                                                                            \
        if (feature_on()) return 0;                                              \
        if (orig_##fn) orig_##fn(self, _cmd);                                    \
        return 0;                                                                \
    }

/* 一参入口 */
#define VOID1_HOOK(fn, cls)                                                      \
    static void (*orig_##fn)(id, SEL, id);                                       \
    static long fn(id self, SEL _cmd, id a1)                                     \
    {                                                                            \
        if (feature_on()) return 0;                                              \
        if (orig_##fn) orig_##fn(self, _cmd, a1);                                \
        return 0;                                                                \
    }

/* 两参入口 */
#define VOID2_HOOK(fn, cls)                                                      \
    static void (*orig_##fn)(id, SEL, id, id);                                   \
    static long fn(id self, SEL _cmd, id a1, id a2)                              \
    {                                                                            \
        if (feature_on()) return 0;                                              \
        if (orig_##fn) orig_##fn(self, _cmd, a1, a2);                            \
        return 0;                                                                \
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
static long hk_nav_do_show(id self, SEL _cmd, id banner, id config)
{
    if (feature_on()) return 0;
    if (orig_nav_do_show) orig_nav_do_show(self, _cmd, banner, config);
    return 0;
}

/* 两参：handleBannerItemModelsFromDubhe:timing:（第二参是整数） */
static void (*orig_manager_items)(id, SEL, id, long);
static long hk_manager_items(id self, SEL _cmd, id models, long timing)
{
    if (feature_on()) return 0;
    if (orig_manager_items) orig_manager_items(self, _cmd, models, timing);
    return 0;
}
/* ============ QQ空间：个人主页 VIP 图标旁的气泡广告 ============ */
static void swz(const char *clsname, const char *selname, IMP newimp, IMP *orig);

/* 开关沿用「QQ空间去广告」那一行的 prefs 键（Core 的键），
 * 关掉那一行时这里的广告也一起恢复。 */
static const char *KEY_QZ_ADS = "QQAllInOne.QZoneAds.Enabled";

static int qz_ads_on(void)
{
    id d = defaults();
    if (!d) return 1;
    id key = ns(KEY_QZ_ADS);
    id obj = send1(d, SELN("objectForKey:"), key);
    if (!obj) return 1;                  /* 没设置过 -> 跟 Core 一样默认去广告 */
    return send1_b(d, SELN("boolForKey:"), key) ? 1 : 0;
}

#define QZ0_HOOK(fn, cls, t)                                                     \
    static void (*orig_##fn)(id, SEL);                                           \
    static long fn(id self, SEL _cmd)                                            \
    {                                                                            \
        if (qz_ads_on()) { qlog("qz0", (t), 0); return 0; }                      \
        if (orig_##fn) orig_##fn(self, _cmd);                                    \
        return 0;                                                                \
    }

#define QZ1_HOOK(fn, cls, t)                                                     \
    static void (*orig_##fn)(id, SEL, id);                                       \
    static long fn(id self, SEL _cmd, id a1)                                     \
    {                                                                            \
        if (qz_ads_on()) { qlog("qz1", (t), 0); return 0; }                      \
        if (orig_##fn) orig_##fn(self, _cmd, a1);                                \
        return 0;                                                                \
    }

QZ1_HOOK(hk_av_update_adv, QZAvatarWrapper, 1)    /* onUpdateVipIconAdv: */
QZ0_HOOK(hk_av_show_bubble, QZAvatarWrapper, 2)   /* showAdvBubble */
QZ1_HOOK(hk_av_setup_apng, QZAvatarWrapper, 3)    /* setupAdvApngView: */

static void (*orig_vipadv_set)(id, SEL, id, id);
static long hk_vipadv_set(id self, SEL _cmd, id info, id uin)
{
    if (qz_ads_on()) { qlog("qz1", 4, 0); return 0; }
    if (orig_vipadv_set) orig_vipadv_set(self, _cmd, info, uin);
    return 0;
}

/* 空间主页「昵称/等级旁」的气泡：来自 IQZ 的活跃说说气泡组件
 * _TtC3IQZ29QZActiveFeedBubbleManagerPart -showBubbleWithType:param:
 * 广告形态为 _TtC3IQZ30QZActiveFeedTianShuAdItemModel（title/desc/jumpUrl/iconUrl）。
 * Swift 类可能晚于插件加载才注册，所以做成懒安装：每次抽屉/主界面出现时试一次。 */
static void (*orig_bubble_show)(id, SEL, long, id);
static void hk_bubble_show(id self, SEL _cmd, long type, id param)
{
    if (qz_ads_on()) { qlog("qz-bubx", type, 0); return; }
    if (orig_bubble_show) orig_bubble_show(self, _cmd, type, param);
}

static id (*orig_renew_pos)(id, SEL);
static id hk_renew_pos(id self, SEL _cmd)
{
    if (qz_ads_on()) {
        qlog("qz-renew", 0, 0);
        return send0(CLS("NSArray"), SELN("array"));
    }
    return orig_renew_pos ? orig_renew_pos(self, _cmd) : 0;
}

static void (*orig_renew_ok)(id, SEL, id, id, unsigned long);
static void hk_renew_ok(id self, SEL _cmd, id a, id b, unsigned long c)
{
    if (qz_ads_on()) { qlog("qz-reok", 0, 0); return; }
    if (orig_renew_ok) orig_renew_ok(self, _cmd, a, b, c);
}

static int g_qz_extra;
static void install_qz_extra(void)
{
    if (g_qz_extra) return;
    if (!CLS("_TtC3IQZ29QZActiveFeedBubbleManagerPart")) return;
    g_qz_extra = 1;
    swz("_TtC3IQZ29QZActiveFeedBubbleManagerPart", "showBubbleWithType:param:",
        (IMP)hk_bubble_show, (IMP *)&orig_bubble_show);
    swz("QZVipRenewalBubbleDubheFetcher", "posItems",
        (IMP)hk_renew_pos, (IMP *)&orig_renew_pos);
    swz("QZVipRenewalBubbleDubheFetcher", "handleSuccess:extInfo:withTiming:",
        (IMP)hk_renew_ok, (IMP *)&orig_renew_ok);
    swz("QZVipScoreTipDubheFetcher", "posItems",
        (IMP)hk_renew_pos, (IMP *)&orig_renew_pos);
    qlog("qz-bub", 1, 0);
}

static void install_qz_hooks(void)
{
    swz("QZAvatarWrapper", "onUpdateVipIconAdv:",
        (IMP)hk_av_update_adv, (IMP *)&orig_hk_av_update_adv);
    swz("QZAvatarWrapper", "showAdvBubble",
        (IMP)hk_av_show_bubble, (IMP *)&orig_hk_av_show_bubble);
    swz("QZAvatarWrapper", "setupAdvApngView:",
        (IMP)hk_av_setup_apng, (IMP *)&orig_hk_av_setup_apng);
    swz("QZVipIconAdvManager", "setVipIconAdvInfo:uin:",
        (IMP)hk_vipadv_set, (IMP *)&orig_vipadv_set);
    install_qz_extra();
    qlog("qz-hooks", 4, 0);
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
/* ============ QQ 设置：屏蔽「会员中心」「免流量」两行 ============ */
/* 设置列表是 QQSetupRelatedViewController 的 dataSources：数组的数组，
 * 每个元素是要渲染的一行（NSString / NSDictionary / 模型对象）。
 * 直接在该属性 setter 上做过滤，行数、行高、点击全部随数据源走，不用改 UIKit 侧。 */

static int text_has(const char *hay, const char *needle)
{
    if (!hay || !needle) return 0;
    return strstr(hay, needle) ? 1 : 0;
}

static int obj_str_has(id obj, const char *needle)
{
    if (!obj || !is_kind(obj, "NSString")) return 0;
    return text_has((const char *)send0(obj, SELN("UTF8String")), needle);
}

static int item_title_matches(id item, const char *needle)
{
    if (!item) return 0;
    if (obj_str_has(item, needle)) return 1;

    static const char *keys[] = { "titleZh", "title", "name", "text", "displayName",
                                  "pluginID", "itemTitle", "itemKey", "key",
                                  "identifier", 0 };
    if (is_kind(item, "NSDictionary")) {
        for (int i = 0; keys[i]; i++) {
            id v = send1(item, SELN("objectForKey:"), ns(keys[i]));
            if (obj_str_has(v, needle)) return 1;
        }
        return 0;
    }
    for (int i = 0; keys[i]; i++) {
        SEL sl = SELN(keys[i]);
        if (!send1_b(item, SELN("respondsToSelector:"), sl)) continue;
        id v = send0(item, sl);
        if (obj_str_has(v, needle)) return 1;
    }
    return 0;
}

static long g_settings_scan;

static id filter_settings_sections(id sections)
{
    if (!sections) return sections;
    if (!is_kind(sections, "NSArray")) return sections;

    long sn = send0_l(sections, SELN("count"));
    if (sn <= 0 || sn > 64) return sections;

    int want_vip = vipcenter_on();
    int want_flow = freetr_on();
    int want_dress = dress_on();
    if (!want_vip && !want_flow && !want_dress) return sections;

    id out = send0(CLS("NSMutableArray"), SELN("array"));
    if (!out) return sections;

    long removed = 0;
    for (long i = 0; i < sn; i++) {
        id sec = send1(sections, SELN("objectAtIndex:"), (id)i);
        if (!sec || !is_kind(sec, "NSArray")) {
            if (sec) send1_v(out, SELN("addObject:"), sec);
            continue;
        }
        long rn = send0_l(sec, SELN("count"));
        if (rn <= 0 || rn > 512) {
            send1_v(out, SELN("addObject:"), sec);
            continue;
        }
        id nsec = send0(CLS("NSMutableArray"), SELN("array"));
        long kept = 0;
        for (long j = 0; j < rn; j++) {
            id it = send1(sec, SELN("objectAtIndex:"), (id)j);
            int drop = 0;
            if (want_vip && item_title_matches(it, "会员中心")) drop = 1;
            if (!drop && want_flow && item_title_matches(it, "免流量")) drop = 1;
            if (!drop && want_dress && item_title_matches(it, "个性装扮")) drop = 1;
            if (drop) { removed++; continue; }
            if (it) { send1_v(nsec, SELN("addObject:"), it); kept++; }
        }
        send1_v(out, SELN("addObject:"), nsec);
        g_settings_scan++;
    }
    qlog("settings", sn, removed);

    if (!removed) return sections;
    return out;
}

static void (*orig_set_datasources)(id, SEL, id);

static void hk_set_datasources(id self, SEL _cmd, id sections)
{
    id v = sections;
    if (vipcenter_on() || freetr_on() || dress_on()) v = filter_settings_sections(sections);
    if (orig_set_datasources) orig_set_datasources(self, _cmd, v);
}

/* ============ 设置页：在真正出现的页面上做数据源清洗 ============
 * 121 的 setDataSources: 钩子在设备上从未被调用（日志无 settings 行），说明
 * QQ 9.3.70 的设置页不是 QQSetupRelatedViewController，而是
 * QQNewSettingsViewController + QQVASEntrySettingProcessor 那一套。
 * 这里换成「页面出现时抓当前 tableView 的 dataSource，按标题剔除对应行」。 */

static id find_table_view(id view, int depth)
{
    if (!view || depth > 10) return 0;
    if (is_kind(view, "UITableView")) return view;
    id subs = send0(view, SELN("subviews"));
    if (!subs) return 0;
    long n = send0_l(subs, SELN("count"));
    if (n <= 0 || n > 200) return 0;
    for (long i = 0; i < n; i++) {
        id r = find_table_view(send1(subs, SELN("objectAtIndex:"), (id)i), depth + 1);
        if (r) return r;
    }
    return 0;
}

/* 两行入口的稳定 ID（来自二进制里的入口配置表）：
 *   会员中心 = em_drawer_super_member，免流量 = em_drawer_sim_card
 * 标题可能被服务端改写成变体，ID 不会，所以双保险。 */
static int item_wanted_off(id it)
{
    if (!it) return 0;
    if (vipcenter_on()) {
        if (item_title_matches(it, "会员中心")) return 1;
        if (item_title_matches(it, "em_drawer_super_member")) return 1;
    }
    if (freetr_on()) {
        if (item_title_matches(it, "免流量")) return 1;
        if (item_title_matches(it, "em_drawer_sim_card")) return 1;
    }
    if (dress_on()) {
        if (item_title_matches(it, "个性装扮")) return 1;
        if (item_title_matches(it, "em_drawer_dress")) return 1;
    }
    return 0;
}

/* 递归清洗：可变数组就地删，不可变数组包成新的再回写 ivar */
static long scrub_obj(id obj, int depth);

static id scrub_array(id arr, int depth, long *rm)
{
    int mutable = is_kind(arr, "NSMutableArray");
    long n = send0_l(arr, SELN("count"));
    if (n <= 0 || n > 4000) return arr;

    long removed_here = 0;
    id work = arr;
    if (!mutable) {
        work = send0(CLS("NSMutableArray"), SELN("array"));
        if (!work) return arr;
    }
    for (long i = 0; i < n; i++) {
        id it = send1(arr, SELN("objectAtIndex:"), (id)i);
        if (!it) continue;
        if (item_wanted_off(it)) { (*rm)++; removed_here++; continue; }  /* 命中：不进新数组 */
        if (depth < 3) {
            id nv = 0;
            long sub = 0;
            if (is_kind(it, "NSArray") || is_kind(it, "NSMutableArray")) {
                nv = scrub_array(it, depth + 1, &sub);
                (*rm) += sub;
            } else {
                scrub_obj(it, depth + 1);
            }
            if (nv && nv != it) {
                if (mutable) send2_v(work, SELN("replaceObjectAtIndex:withObject:"),
                                     (id)i, nv);
                else send1_v(work, SELN("addObject:"), nv);
                continue;
            }
        }
        if (mutable) continue;                               /* 原地保留 */
        send1_v(work, SELN("addObject:"), it);
    }
    if (mutable) return arr;
    if (removed_here == 0) return arr;      /* 没删东西就别换对象：一换就触发模型刷新，图标会丢、页面会卡 */
    return work;
}

static void scrub_ivars(id obj, int depth, long *rm)
{
    Class c = object_getClass(obj);
    int hops = 0;
    while (c && hops < 6) {
        unsigned int cnt = 0;
        Ivar *list = class_copyIvarList(c, &cnt);
        if (list) {
            for (unsigned int i = 0; i < cnt; i++) {
                const char *type = ivar_getTypeEncoding(list[i]);
                if (!type || type[0] != '@') continue;
                id v = 0;
                v = object_getIvar(obj, list[i]);
                if (!v) continue;
                if ((is_kind(v, "NSArray") || is_kind(v, "NSMutableArray"))) {
                    long before = *rm;
                    id nv = scrub_array(v, depth + 1, rm);
                    if (nv && nv != v && *rm > before) {
                        const char *nm = ivar_getName(list[i]);
                        if (nm && send1_b(obj, SELN("respondsToSelector:"),
                                          SELN("setValue:forKey:"))) {
                            send2_v(obj, SELN("setValue:forKey:"), nv, ns(nm));
                        }
                        qlog("scrub-set", before, *rm);
                    }
                } else if (depth < 2) {
                    scrub_obj(v, depth + 1);
                }
            }
            free(list);
        }
        c = send0((id)c, SELN("superclass"));
        c = c ? c : 0;
        hops++;
        if (c == CLS("NSObject")) break;
    }
}

/* 入口配置很多是以字典形式存放（键就是 pluginID / titleZh） */
static void scrub_dict(id d, int depth, long *rm)
{
    int mutable = is_kind(d, "NSMutableDictionary");
    id keys = send0(d, SELN("allKeys"));
    long n = keys ? send0_l(keys, SELN("count")) : 0;
    if (n <= 0 || n > 4000) return;
    for (long i = 0; i < n; i++) {
        id k = send1(keys, SELN("objectAtIndex:"), (id)i);
        if (!k) continue;
        if (item_wanted_off(k)) {
            if (mutable) { send1_v(d, SELN("removeObjectForKey:"), k); (*rm)++; }
            continue;
        }
        id v = send1(d, SELN("objectForKey:"), k);
        if (!v) continue;
        if (item_wanted_off(v)) {
            if (mutable) { send1_v(d, SELN("removeObjectForKey:"), k); (*rm)++; continue; }
            continue;
        }
        if (depth < 3) {
            if (is_kind(v, "NSArray") || is_kind(v, "NSMutableArray")) {
                long sub = 0; scrub_array(v, depth + 1, &sub); (*rm) += sub;
            } else if (is_kind(v, "NSDictionary") || is_kind(v, "NSMutableDictionary")) {
                scrub_dict(v, depth + 1, rm);
            }
        }
    }
}

static long scrub_obj(id obj, int depth)
{
    if (!obj || depth > 3) return 0;
    long rm = 0;
    if (is_kind(obj, "NSArray") || is_kind(obj, "NSMutableArray")) {
        scrub_array(obj, depth, &rm);
        return rm;
    }
    if (is_kind(obj, "NSDictionary") || is_kind(obj, "NSMutableDictionary")) {
        scrub_dict(obj, depth, &rm);
        return rm;
    }
    scrub_ivars(obj, depth, &rm);
    return rm;
}

static void (*orig_ns_appear)(id, SEL, signed char);

static void hk_ns_appear(id self, SEL _cmd, signed char animated)
{
    if (orig_ns_appear) orig_ns_appear(self, _cmd, animated);
    install_qz_extra();

    id tv = find_table_view(send0(self, SELN("view")), 0);
    if (!tv) { qlog("ns-tv", 0, 0); return; }
    id ds = send0(tv, SELN("dataSource"));
    long rows = send0_l(tv, SELN("numberOfSections"));
    long rm = 0;
    if (ds) {
        static id seen[12];
        static int seen_n;
        int dup = 0;
        for (int i = 0; i < seen_n; i++) if (seen[i] == ds) { dup = 1; break; }
        if (dup) { qlog("ns-skip", 1, 0); return; }      /* 同一个 dataSource 不再洗第二次 */
        if (seen_n < 12) seen[seen_n++] = ds;
        /* 对象图清洗只在设置家族页做，其它页一律跳过（聊天/空间/动态没有这两行） */
        if (is_setting_name(cls_name(self))) { hot_begin(); rm = scrub_obj(ds, 0); hot_end("hot-scrub", 1); }
    }
    qlog("ns-scrub", rm, rows);
    if (rm > 0) send0_v(tv, SELN("reloadData"));
}

/* ============ QQ 抽屉（侧栏）：屏蔽「会员中心」「免流量」入口 ============ */
/* 这两条不是设置页表格的行，而是抽屉的入口插件（DrawerBusinessPlugin，
 * 字段 pluginID/title/desc/order/action/enableNormal…），由 DrawerDyConfigEngine
 * 从服务端 JSON 拼出来后交给列表。已确认 pluginID：
 *   会员中心 = em_drawer_super_member，免流量 = em_drawer_sim_card
 *
 * 1.120~1.132 的教训（务必保留）：
 *  · 只在「构建后交给调用方」那一步原地删，才是真生效的；
 *  · 不可变数组重建副本这条路 QQ 会忽略（1.124 就是 0 效果）；
 *  · 但原地删不可逆，所以开关变化时必须让引擎重建数据（resetCachePlugin/refreshOriPlugins）
 *    并销毁抽屉内容 VC，否则关掉开关也回不来。
 *  · 任何对整棵对象图的递归扫描都会拖死主线程（8BADF00D watchdog），一律禁止。 */

static id g_drawer_vc;
static long g_mask = -1;

/* 判断一个入口对象是不是要屏蔽的那两条（标题 + 稳定 pluginID 双保险；
 * depth 允许穿透一层 viewModel/bizData 包装，不碰集合，避免拖慢主线程） */
static int plugin_off_d(id p, int depth)
{
    if (!p) return 0;
    int want_vip = vipcenter_on();
    int want_flow = freetr_on();
    int want_dress = dress_on();
    if (!want_vip && !want_flow && !want_dress) return 0;

    if (is_kind(p, "NSString")) {
        const char *s = (const char *)send0(p, SELN("UTF8String"));
        if (!s) return 0;
        if (want_vip && strstr(s, "em_drawer_super_member")) return 1;
        if (want_flow && strstr(s, "em_drawer_sim_card")) return 1;
        if (want_dress && strstr(s, "em_drawer_dress")) return 1;
        if (want_vip && strstr(s, "会员中心")) return 1;
        if (want_flow && strstr(s, "免流量")) return 1;
        if (want_dress && strstr(s, "个性装扮")) return 1;
        return 0;
    }
    if (is_kind(p, "NSDictionary")) {
        id pid = send1(p, SELN("objectForKey:"), ns("pluginID"));
        if (plugin_off_d(pid, depth - 1)) return 1;
        id t = send1(p, SELN("objectForKey:"), ns("titleZh"));
        if (!t) t = send1(p, SELN("objectForKey:"), ns("title"));
        return plugin_off_d(t, depth - 1);
    }
    SEL spid = SELN("pluginID");
    if (send1_b(p, SELN("respondsToSelector:"), spid)) {
        id v = send0(p, spid);
        if (v && is_kind(v, "NSString")) {
            const char *sv = (const char *)send0(v, SELN("UTF8String"));
            if (sv) {
                if (want_vip && strstr(sv, "em_drawer_super_member")) return 1;
                if (want_flow && strstr(sv, "em_drawer_sim_card")) return 1;
                if (want_dress && strstr(sv, "em_drawer_dress")) return 1;
            }
        }
    }
    const char *tkeys[3]; tkeys[0] = "titleZh"; tkeys[1] = "title"; tkeys[2] = 0;
    for (int i = 0; tkeys[i]; i++) {
        SEL st = SELN(tkeys[i]);
        if (!send1_b(p, SELN("respondsToSelector:"), st)) continue;
        id v = send0(p, st);
        if (v && is_kind(v, "NSString")) {
            const char *sv = (const char *)send0(v, SELN("UTF8String"));
            if (!sv) continue;
            if (want_vip && strstr(sv, "会员中心")) return 1;
            if (want_flow && strstr(sv, "免流量")) return 1;
            if (want_dress && strstr(sv, "个性装扮")) return 1;
        }
    }
    if (depth > 0) {
        const char *ckeys[6] = {"bizData", "plugin", "pluginModel", "model", "data", 0};
        for (int i = 0; ckeys[i]; i++) {
            SEL sc = SELN(ckeys[i]);
            if (!send1_b(p, SELN("respondsToSelector:"), sc)) continue;
            id c = send0(p, sc);
            if (c && c != p && plugin_off_d(c, depth - 1)) return 1;
        }
    }
    return 0;
}

static int plugin_off(id p)
{
    return plugin_off_d(p, 2);
}

static int is_arr(id v)
{
    return v && (is_kind(v, "NSArray") || is_kind(v, "NSMutableArray"));
}

/* 抽一份「过滤后的可变副本」：不可变/被别处共享的数组都不动，避免 1.125 那种
 * 「把不可变数组塞回去 -> QQ 后面 addObject: 崩 / 列表清空」的老问题；
 * 因为每次都新建副本，开关回切时只要重建抽屉就会拿到完整数据，天然可逆。 */
static id prune_arr(id arr)
{
    if (!is_arr(arr)) return arr;
    long n = send0_l(arr, SELN("count"));
    if (n <= 0 || n > 4000) return arr;
    long hit = 0;
    id out = send1(CLS("NSMutableArray"), SELN("arrayWithCapacity:"), (id)n);
    if (!out) return arr;
    for (long i = 0; i < n; i++) {
        id it = send1(arr, SELN("objectAtIndex:"), (id)i);
        if (it && plugin_off(it)) { hit++; continue; }
        if (it) send1_v(out, SELN("addObject:"), it);
    }
    if (!hit) return arr;
    qlog("dz-prune", hit, n);
    return out;
}

static id g_engine;

#define DZ_SET_HOOK(CLSNAME, SELNAME, TAG)                                  \
    static void (*orig_##TAG)(id, SEL, id);                                 \
    static void hk_##TAG(id self, SEL _cmd, id arr)                         \
    {                                                                       \
        if (orig_##TAG) orig_##TAG(self, _cmd, prune_arr(arr));             \
    }                                                                       \
    static void hook_##TAG(void)                                            \
    {                                                                       \
        swz(CLSNAME, SELNAME, (IMP)hk_##TAG, (IMP *)&orig_##TAG);           \
    }

DZ_SET_HOOK("DrawerDyConfigEngine", "setOriPlugins:", dz_ori)
DZ_SET_HOOK("DrawerDyConfigEngine", "setFilterPlugins:", dz_flt)
DZ_SET_HOOK("NewDrawerContentViewModel", "setConfigDataSource:", vm_cfg)
DZ_SET_HOOK("NewDrawerContentViewModel", "setLocalDataSource:", vm_loc)
DZ_SET_HOOK("NewDrawerContentViewModel", "setDataSource:", vm_ds)
DZ_SET_HOOK("NewDrawerListViewPart", "setDataSource:", lv_ds)
DZ_SET_HOOK("NewTabDrawerListViewPart", "setDataSource:", tlv_ds)

static id (*orig_dz_source)(id, SEL);
static id hk_dz_source(id self, SEL _cmd)
{
    g_engine = self;
    return prune_arr(orig_dz_source ? orig_dz_source(self, _cmd) : 0);
}

static id (*orig_vm_getds)(id, SEL);
static id hk_vm_getds(id self, SEL _cmd)
{
    return prune_arr(orig_vm_getds ? orig_vm_getds(self, _cmd) : 0);
}

/* 引擎重来一遍：清缓存 + 重新拉插件表，让开关状态重新作用于完整数据 */
static void qrc_refresh_engine(void)
{
    if (!g_engine) return;
    if (send1_b(g_engine, SELN("respondsToSelector:"), SELN("resetCachePlugin")))
        send0_v(g_engine, SELN("resetCachePlugin"));
    if (send1_b(g_engine, SELN("respondsToSelector:"), SELN("refreshOriPlugins")))
        send0_v(g_engine, SELN("refreshOriPlugins"));
}

static void qrc_reset_drawer(void)
{
    qrc_refresh_engine();
    if (g_drawer_vc &&
        send1_b(g_drawer_vc, SELN("respondsToSelector:"),
                SELN("destroyContentsViewController")))
        send0_v(g_drawer_vc, SELN("destroyContentsViewController"));
    qlog("dz-reset", (long)vipcenter_on(), (long)freetr_on());
}

static void (*orig_drawer_will)(id, SEL, signed char);
static void hk_drawer_will(id self, SEL _cmd, signed char animated)
{
    if (orig_drawer_will) orig_drawer_will(self, _cmd, animated);
    install_qz_extra();
    g_drawer_vc = self;
    long m = (vipcenter_on() ? 2 : 0) | (freetr_on() ? 1 : 0) | (dress_on() ? 4 : 0);
    if (g_mask >= 0 && m != g_mask) qrc_reset_drawer();
    g_mask = m;
}

/* 抽屉的官方过滤管线：DrawerInterceptionProcessor -process:（输入插件表，返回过滤后的表）。
 * 这是唯一确定会被调用的汇聚点；返回副本，开关回切后重建即恢复。 */
static id (*orig_dz_proc)(id, SEL, id);
static id hk_dz_proc(id self, SEL _cmd, id arr)
{
    id r = orig_dz_proc ? orig_dz_proc(self, _cmd, arr) : arr;
    long n = is_arr(r) ? send0_l(r, SELN("count")) : -1;
    id out = prune_arr(r);
    qlog("dz-proc", n, (out != r) ? 1 : 0);
    return out;
}

/* 兜底：万一某条路绕过了数据层，就在 cell 生成时把命中的 cell 内容区隐藏。
 * 只动 contentView 的 hidden（BOOL，可复位），不碰子视图，复用不会串行。 */
static void set_cell_hidden(id cell, int hide)
{
    if (!cell) return;
    id cv = send0(cell, SELN("contentView"));
    if (cv) send1_v(cv, SELN("setHidden:"), (id)(long)(hide ? 1 : 0));
}

static id cell_matches(id cell)
{
    if (!cell) return 0;
    SEL sb = SELN("bizData");
    if (send1_b(cell, SELN("respondsToSelector:"), sb)) {
        id b = send0(cell, sb);
        if (b && plugin_off(b)) return b;
    }
    return 0;
}

static void (*orig_cell_biz)(id, SEL, id);
static void hk_cell_biz(id self, SEL _cmd, id biz)
{
    if (orig_cell_biz) orig_cell_biz(self, _cmd, biz);
    int off = (biz && plugin_off(biz)) ? 1 : 0;
    set_cell_hidden(self, off);
    if (off) qlog("dz-cell", 1, 0);
}

static void (*orig_cell_vm)(id, SEL, id);
static void hk_cell_vm(id self, SEL _cmd, id vm)
{
    if (orig_cell_vm) orig_cell_vm(self, _cmd, vm);
    int off = (cell_matches(self) || (vm && plugin_off(vm))) ? 1 : 0;
    set_cell_hidden(self, off);
    if (off) qlog("dz-cell", 1, 0);
}

static void (*orig_lv_cell)(id, SEL, id, id, id);
static void hk_lv_cell(id self, SEL _cmd, id listView, id cell, id ip)
{
    if (orig_lv_cell) orig_lv_cell(self, _cmd, listView, cell, ip);
    int off = (cell && cell_matches(cell)) ? 1 : 0;
    set_cell_hidden(cell, off);
}

static void (*orig_load_cfg)(id, SEL);
static void hk_load_cfg(id self, SEL _cmd)
{
    if (orig_load_cfg) orig_load_cfg(self, _cmd);
    id ds = 0;
    SEL sds = SELN("dataSource");
    if (send1_b(self, SELN("respondsToSelector:"), sds)) ds = send0(self, sds);
    long n = is_arr(ds) ? send0_l(ds, SELN("count")) : -1;
    qlog("dz-loadcfg", n, 0);
}

static void install_drawer_hooks(void)
{
    hook_dz_ori();
    hook_dz_flt();
    hook_vm_cfg();
    hook_vm_loc();
    hook_vm_ds();
    hook_lv_ds();
    hook_tlv_ds();
    swz("DrawerDyConfigEngine", "askForDataSource",
        (IMP)hk_dz_source, (IMP *)&orig_dz_source);
    swz("NewDrawerContentViewModel", "dataSource",
        (IMP)hk_vm_getds, (IMP *)&orig_vm_getds);
    swz("DrawerInterceptionProcessor", "process:",
        (IMP)hk_dz_proc, (IMP *)&orig_dz_proc);
    swz("DrawerTableViewCell", "setBizData:",
        (IMP)hk_cell_biz, (IMP *)&orig_cell_biz);
    swz("DrawerTableViewCell", "reusedWithViewModel:",
        (IMP)hk_cell_vm, (IMP *)&orig_cell_vm);
    swz("NewDrawerListViewPart", "listView:didGenerateCell:forRowAtIndexPath:",
        (IMP)hk_lv_cell, (IMP *)&orig_lv_cell);
    swz("NewDrawerContentViewModel", "loadConfigData",
        (IMP)hk_load_cfg, (IMP *)&orig_load_cfg);
    swz("DrawerViewController", "viewWillAppear:",
        (IMP)hk_drawer_will, (IMP *)&orig_drawer_will);
    qlog("dz-hooks", CLS("DrawerInterceptionProcessor") ? 1 : 0,
         CLS("NewDrawerContentViewModel") ? 1 : 0);
}

/* ============ 常驻巡检：仅扫相册/空间底部广告横幅，不做任何改色 ============ */
static int g_tick_n;
static void qrc_tick(id self, SEL _cmd, id arg)
{
    (void)arg; (void)_cmd;
    sweep_album_ad_windows();
    g_tick_n++;
    double iv = (g_tick_n < 40) ? 0.05 : 0.5;
    if (responds(self, "performSelector:withObject:afterDelay:"))
        send3_d(self, SELN("performSelector:withObject:afterDelay:"),
                SELN("qrcTick:"), (id)0, iv);
}
static id g_ticker;
static void start_ticker(void)
{
    if (g_ticker) return;
    id o = ((id (*)(id, SEL))objc_msgSend)((id)CLS("NSObject"), SELN("alloc"));
    g_ticker = o ? keep(send0(o, SELN("init"))) : 0;
    if (g_ticker && CLS("NSObject"))
        p_class_addMethod(CLS("NSObject"), SELN("qrcTick:"), (IMP)qrc_tick, "v@:@");
    if (g_ticker && responds(g_ticker, "performSelector:withObject:afterDelay:"))
        send3_d(g_ticker, SELN("performSelector:withObject:afterDelay:"),
                SELN("qrcTick:"), (id)0, 0.15);
}
static void install_settings_hooks(void)
{
    swz("QQSetupRelatedViewController", "setDataSources:",
        (IMP)hk_set_datasources, (IMP *)&orig_set_datasources);
    swz("QQNewSettingsViewController", "viewDidAppear:",
        (IMP)hk_ns_appear, (IMP *)&orig_ns_appear);
    qlog("set-hooks", CLS("QQSetupRelatedViewController") ? 1 : 0, 0);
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

/* ============ 入口 ============ */
static void bind_symbols(void)
{
    p_objc_getClass = objc_getClass;
    p_sel_registerName = sel_registerName;
    p_class_getInstanceMethod = class_getInstanceMethod;
    p_method_getImplementation = method_getImplementation;
    p_method_setImplementation = method_setImplementation;
    p_class_addMethod = class_addMethod;
    p_objc_allocateClassPair = objc_allocateClassPair;
    p_objc_registerClassPair = objc_registerClassPair;
    p_objc_getClassList = objc_getClassList;
    p_class_getName = class_getName;

}
static void *qqrc_bootstrap(void *arg)
{
    (void)arg;
    int i = 0;
    for (; i < 600; i++) {                 /* 最多等 30 秒 */
        bind_symbols();
        if (p_objc_getClass && p_sel_registerName) {
            if (p_objc_getClass("NSObject")) break;
        }
        usleep(50 * 1000);
    }
    qlog("bootstrap", i, (p_objc_getClass && p_objc_getClass("NSObject")) ? 1 : 0);
    if (!p_objc_getClass || !p_sel_registerName) return 0;
    if (!p_objc_getClass("NSObject")) return 0;

    qlog("init", 1, CLS("QAICoreSettingsPage") ? 1 : 0);
#ifdef SAFE_LOGONLY
    /* 诊断版：只写日志，完全不碰任何 ObjC 方法，用来确认“能不能安全地活下来” */
    qlog("safe-mode", 1, 0);
    for (int k = 0; k < 20; k++) {
        qlog("beat", k, CLS("QAICoreSettingsPage") ? 1 : 0);
        usleep(1000 * 1000);
    }
    return 0;
#endif
    install_ad_hooks();
    install_qz_hooks();
    install_settings_hooks();
    install_drawer_hooks();
    install_ui_hooks();

    /* 本体（Core）是另一个 tweak，注入顺序可能在我们之后；这里直接用本线程轮询，
     * 不依赖 NSThread，保证设置页类一出现就挂上 hook。 */
    for (int j = 0; j < 600 && !page_class; j++) {
        if (CLS("QAICoreSettingsPage")) install_ui_hooks();
        else usleep(100 * 1000);
    }
    qlog("watch-done", page_class ? 1 : 0, 0);
    return 0;
}
void qrc_entry(const char *why);

static int g_entered;

void qrc_entry(const char *why)
{
    if (g_entered) return;
    g_entered = 1;

    qlog("enter", 205, 0);                 /* 版本标记：看到 enter 就说明入口活了 */
    qlog(why, 1, 0);                        /* 到底是 ctor 还是 load 先进来的 */
    bind_symbols();
    qlog("sym", p_objc_getClass ? 1 : 0, 1);
    qlog("ctor", 1, (p_objc_getClass && p_objc_getClass("NSObject")) ? 1 : 0);
    start_ticker();
#ifdef PROBE_CRASH
    /* 探针版：故意在初始化器里空指针写，用来确认 dyld 到底有没有调用我们的初始化器 */
    *(volatile int *)0 = 0x515243;
    return;
#endif

    pthread_t th;
    if (pthread_create(&th, 0, qqrc_bootstrap, 0) != 0) {
        qqrc_bootstrap(0);                 /* 起线程失败就同步阻塞等 */
    }
}

__attribute__((constructor)) static void qq_all_in_one_main_init(void)
{
    qrc_entry("entry-ctor");
}
