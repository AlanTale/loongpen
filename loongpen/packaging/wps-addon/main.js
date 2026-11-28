/* ============================================================================
 * main.js —— loongpen 的 WPS 演示加载项（在 WPS 内置 Chromium 中运行）
 *
 * 作用：把「WPS 当前真实页码 / 总页数 / 是否发生真实翻页」推送给 loongpen
 *       进程，使批注始终与 WPS 的实际页面绑定。
 *
 * 为什么必须这么做：WPS Linux 版没有官方 D-Bus 放映接口，外部进程无法可靠
 * 得知"真翻页"还是"页内动画"。而 WPS 官方加载项 JSAPI 里这两件事是**不同事件**
 * （事件名以官方 `wpp-jsapi-declare` 的 WppApiEvent 声明为准）：
 *     SlideShowNextSlide —— 即将切换到下一张幻灯片（真实翻页）
 *     SlideShowNextClick —— 页内单击动画（不改变物理页码）
 *   注意：`SlideShowNextBuild` 是 PowerPoint VBA 的事件名，**不在 WPS 加载项
 *   的 ApiEvent 声明里**，注册它不会生效（旧版本代码误用过，已改正）。
 *   且 `SlideShowWindow.View.Slide.SlideIndex` 就是物理页页码、
 *   `ActivePresentation.Slides.Count` 就是总页数。
 *   本加载项把这两条信息原样转发给 loongpen，由 loongpen 侧 PageTracker
 *   判定"是否真的翻页"。
 *
 * 传输：HTTP POST 到 127.0.0.1:<BRIDGE_PORT>/event（loongpen 侧服务端见
 *       src/wps/WpsBridge.h）。三级兜底：fetch → sendBeacon → XHR，任一条
 *       可用即可送达（POST 到达服务端即生效，不依赖响应可读）。
 *
 * 反向通道（loongpen → 本加载项）：GET /cmd 长轮询接收
 *       「上一页/下一页/退出」命令，用官方 SlideShowView.Next/Previous/Exit
 *       在本进程内执行后回执 ack（见下方"命令通道"段）。这是翻页/退出的
 *       首选路径 —— 外部注入键盘会让 WPS 放映状态机卡在换页动画中。
 *
 * 【部署前提】加载项目录必须同时包含 index.html / main.js / ribbon.xml /
 *   manifest.xml（官方 wpsjs 离线包同样由这四个文件构成）。
 *   index.html 是 WPS 打开的入口网页，它同步引入本文件；缺它时本文件根本不会
 *   被执行（症状：功能区报 "OnAddinLoad is not defined"、桥永不连通）。
 *
 * 【现场验证清单】（首次部署时按顺序确认，日志打印到 WPS 调试器 Console）
 *   1. 本加载项是否被 WPS 加载：Console 出现 "[loongpen] 事件订阅成功数 6/6"
 *      （6/6 表示官方声明中的六类放映事件均注册成功；非 0 即表示 ApiEvent
 *      可用）。看不到该行说明加载项未加载 —— 见 install-wps-addon.sh。
 *   2. 桥是否连通：loongpen 侧以 LOONGPEN_DEBUG=1 运行，日志出现
 *      "WPS 加载项桥已连通"。
 *   3. 翻页是否被识别：放映中翻一页，loongpen 日志应出现
 *      "确认真实翻页 → N（来源 wps-addon）"。
 *   4. 页内动画不应触发翻页：在带动画的页上点一下只播放动效，
 *      loongpen 日志应只有"页内动画步进（页码保持 N…）"，**没有**
 *      "确认真实翻页"。
 *   5. 放映态判定（show 字段）可用：放映中为 1、编辑态（含全屏/最大化）
 *      为 0。这是 loongpen 判定"到底有没有在放映"的**唯一**来源 ——
 *      若恒为 -1（探针全失败），loongpen 视为"本条未给出结论"，沿用既有判定；
 *      本次放映若从未收到明确判定，则不会弹出侧边栏（不再退回窗口特征判定）。
 *   6. 总页数（total 字段）可用：放映中应为文档实际页数（例如 20 页的
 *      PPT 上报 total=20）。Console 的 [loongpen] 日志可查看（功能区选项卡
 *      默认隐藏，诊断入口以 Console 为准）；loongpen 侧日志应出现 "放映总页数 → N"。
 *   7. 放映态探针优先走官方 `View.State`。桌面加载项返回
 *      `PpSlideShowState` 数值枚举（1 Running / 2 Paused / 3 BlackScreen /
 *      4 WhiteScreen / 5 Done），WebOffice 在线版返回字符串
 *      'play'/'edit'/'masterView'；两种形态都支持。旧版 WPS 无此属性时
 *      自动退回①~③交叉探针，行为不变。
 *
 * 注意：Chromium 对后台页面会节流定时器（可能降到约 1 次/秒），因此轮询
 *       节拍在极端情况下会变慢；但真实翻页有事件驱动路径，仍然是即时的。
 * ==========================================================================*/

'use strict';

// 必须与 src/wps/WpsBridge.h 的 WpsBridgeImpl::kDefaultPort 保持一致
var BRIDGE_PORT = 39674;
var POLL_MS = 300;        // 轮询 SlideIndex（兜底：事件不触发时的保险）
var HEARTBEAT_MS = 1000;  // 心跳（让 loongpen 判定"桥在线"）
var MAX_BOOT_TRIES = 100; // 等待 WPS 注入 JSAPI 的最长尝试次数（×300ms）
var MAX_WIRE_TRIES = 30;  // Application 已就绪但 ApiEvent 晚注入时的重试次数（×2s）
// 相邻两次翻页命令的最小间隔。官方 JSAPI 不像键盘那样自带"动画中忽略"
// 保护：换页动画还没走完就再调 Next/Previous，可能让 WPS 停在"动画进行中"
// （与外部注入键盘同一后果，只能杀进程恢复）。连点/积压命令在此被丢弃。
var PAGE_CMD_MIN_GAP_MS = 350;

var booted = false;
var timer = null;
var lastPage = -1;        // 上一次上报的页码（-1 = 未知/未放映）
var playing = false;
var lastBeatMs = 0;
// 已收到退场事件（SlideShowEnd）。部分 WPS 版本的放映窗口在退场后**长期**
// 可读（不是仅 1~2 秒），若靠"退场后 N 秒"的定时抑制，窗口一旦超过 N 秒仍
// 存在，轮询就会把旧页码当成新会话重新上报（假重进：退出放映后页码/放映态
// 又被拉回放映中）。因此改为**事件驱动**：退场后一直抑制旧页，直到收到
// 新的 SlideShowBegin 才解除。事件通道不可用时不会收到 end，本标志恒为
// false，轮询兜底路径不受影响。
var showEnded = false;
// 退场瞬间仍可读到的页码（退场时放映窗口往往尚未销毁）。用于把"旧窗口残留
// 返回同一页"与新放映（读到不同页）区分开：只有后者才允许解除抑制。
var endedPage = -1;
var eventsWired = false;  // 演示事件已成功注册过（注册成功后不再重试）
var cmdStarted = false;   // 命令长轮询已启动（只启动一次）

// 本加载项订阅的事件。事件名必须取自 WPS 官方加载项声明
// （wpp-jsapi-declare 的 WppApiEvent），`SlideShowNextBuild` 等 VBA 专有
// 事件名不在其中，注册后不会触发。
var EVENT_NAMES = ['SlideShowBegin', 'SlideShowEnd', 'SlideShowNextSlide',
                   'SlideShowOnNext', 'SlideShowOnPrevious', 'SlideShowNextClick'];

function log() {
    try {
        console.log.apply(console,
            ['[loongpen]'].concat(Array.prototype.slice.call(arguments)));
    } catch (e) { /* 忽略日志失败 */ }
}

// 取 WPS 根对象。依据官方类型声明（wpp-jsapi-declare 的 index.d.ts）：
//   declare const Application: WPSMergedRoot;
//   declare const wps: WPSMergedRoot;      // 与 Application 同属合并后的根对象
//   interface Window { readonly Application: ...; readonly wps: ...; }
// 即 `wps` 本身就是 Application 对象（已合并加载项 API），**并没有**再套一层
// `wps.Application`。因此这里必须把 `wps` 本体也当作根对象，否则在只注入
// `window.wps`（未暴露 `window.Application`）的版本里会误判为 JSAPI 不可用，
// 事件与页码桥整体失效。官方模板一律走 `window.Application`，优先级保持不变。
function app() {
    try {
        if (typeof window !== 'undefined' && window.Application) return window.Application;
    } catch (e) { }
    try {
        if (typeof Application !== 'undefined' && Application) return Application;
    } catch (e) { }
    try {
        if (typeof window !== 'undefined' && window.wps)
            return window.wps.Application || window.wps;
    } catch (e) { }
    try {
        if (typeof wps !== 'undefined' && wps)
            return wps.Application || wps;
    } catch (e) { }
    return null;
}

// 事件名既可能是字符串，也可能由 ApiEvent 暴露为常量对象成员。
// 只接受**字符串**形式的常量：若同名成员是函数或对象，把它当事件名传给
// AddApiEventListener 会注册失败，此时必须回退到官方字符串字面量。
function evName(name) {
    try {
        var a = app();
        var v = (a && a.ApiEvent) ? a.ApiEvent[name] : null;
        if (typeof v === 'string' && v) return v;
    } catch (e) { }
    return name;
}

function addEvent(name, fn) {
    try {
        var a = app();
        if (a && a.ApiEvent && a.ApiEvent.AddApiEventListener) {
            a.ApiEvent.AddApiEventListener(evName(name), fn);
            return true;
        }
    } catch (e) { }
    try {
        if (typeof wps !== 'undefined' && wps.ApiEvent
            && wps.ApiEvent.AddApiEventListener) {
            wps.ApiEvent.AddApiEventListener(name, fn);
            return true;
        }
    } catch (e) { }
    return false;   // 失败由 wireEvents 汇总输出，避免重试时逐条刷屏
}

// 从官方事件回调传入的 SlideShowWindow 读物理页码（SlideIndex，1 起）。
// 依据官方声明（addon.wpp.d.ts 的 WppApiEvent）：
//   SlideShowBegin / SlideShowNextSlide / SlideShowOnNext / SlideShowOnPrevious
//   的回调参数都是 SlideShowWindow，SlideShowNextClick 是 (SlideShowWindow, Effect)。
// 事件发生瞬间 `ActivePresentation` 可能因焦点切换指向别的文档，而回调参数
// 才是"本次事件的放映窗口"，用它读页更贴合官方语义、也更可靠。
// 读不到返回 -1，由调用方回退到 readPage()。
function windowPage(wn) {
    try {
        if (wn && wn.View) {
            var s = wn.View.Slide;          // 未放映/切换中可能抛异常
            var idx = s ? s.SlideIndex : undefined;
            if (typeof idx === 'number' && idx > 0) return idx;
        }
    } catch (e) { }
    return -1;
}

// 读取物理页页码（SlideIndex，1 起）。未放映/不可用时返回 -1。
function readPage() {
    try {
        var a = app();
        if (!a) return -1;
        var w = a.ActivePresentation.SlideShowWindow;   // 无文档时可能抛异常
        return windowPage(w);
    } catch (e) {
        return -1;
    }
}

// 页内动画步索引：只作诊断，不参与页码判定。
// wn 为事件回调参数时优先读该放映窗口（与页码读取同一理由）。
function readClickIndexFor(wn) {
    try {
        if (wn && wn.View && wn.View.GetClickIndex) {
            var n1 = wn.View.GetClickIndex();
            if (typeof n1 === 'number') return n1;
        }
    } catch (e) { }
    return readClickIndex();
}

function readClickIndex() {
    try {
        var a = app();
        if (!a) return -1;
        var v = a.ActivePresentation.SlideShowWindow.View;
        if (!v) return -1;
        var n = v.GetClickIndex();
        return (typeof n === 'number') ? n : -1;
    } catch (e) {
        return -1;
    }
}

// 读取总页数（WPS 官方 `ActivePresentation.Slides.Count`）。不可用时返回 -1。
// 与当前页码不同：Slides.Count 只在有活动演示文稿时即可读，不依赖放映态。
function readTotal() {
    try {
        var a = app();
        if (!a || !a.ActivePresentation) return -1;
        var slides = a.ActivePresentation.Slides;
        if (!slides) return -1;
        var n = slides.Count;
        return (typeof n === 'number' && n > 0) ? n : -1;
    } catch (e) {
        return -1;
    }
}

/* ---------------------------------------------------------------------------
 * 命令通道（loongpen → 本加载项）——侧边栏「上一页 / 下一页 / 退出」
 *
 * 为什么由加载项执行而不是外部注入键盘（XTEST）：
 *   现场缺陷——外部注入的翻页键会让 WPS 放映状态机停在"换页动画进行中"，
 *   此后侧边栏三个按钮与 WPS 自带放映命令一起被忽略；只有用 WPS 自己的方式
 *   （方向键/点画面）再走一次动画才恢复一次，再次翻页又复现。退出放映/重进
 *   都不清除该状态，必须强杀全部 WPS 进程。改用 WPS 官方 JSAPI 在 WPS 进程
 *   内执行，与用户点 WPS 自身按钮是**同一入口**，不再打断放映状态机。
 *
 * 传输：GET http://127.0.0.1:<BRIDGE_PORT>/cmd 长轮询（无命令时挂起）。
 *   用长轮询而不是定时轮询，是因为 Chromium 会节流后台页面的定时器（可能降到
 *   1 次/秒），而网络回调不受节流影响——按钮响应延迟与页面是否在前台无关。
 *   执行后 POST {"ev":"ack","seq":N,"ok":1} 回执；loongpen 收到超时只留痕，
 *   **不会**再回退 D-Bus/XTEST（外部注入会把 WPS 卡在换页动画中）。
 *   相邻两次翻页至少间隔 PAGE_CMD_MIN_GAP_MS：动画未走完时的连点会被丢弃，
 *   避免官方 JSAPI 在动画中途再触发一次换页。
 * ------------------------------------------------------------------------- */

// 当前放映视图（SlideShowView）。未放映/无文档/读取异常时返回 null。
// 放映已结束但窗口尚未销毁的版本（见文件头 showEnded 注释）也会返回 null：
// 对 State=5(Done) 的窗口调 Next/Exit 没有意义，且可能干扰放映状态机。
function currentView() {
    try {
        var a = app();
        if (!a) return null;
        var w = a.ActivePresentation.SlideShowWindow;
        if (!w) return null;
        var v = w.View || null;
        if (!v) return null;
        try {
            var st = v.State;
            if (typeof st === 'number' && st === 5) return null;   // Done
            if (typeof st === 'string' && st.toLowerCase() === 'edit') return null;
        } catch (e) { }
        return v;
    } catch (e) {
        return null;
    }
}

// 上一次成功执行翻页命令的时刻（用于 PAGE_CMD_MIN_GAP_MS 连点保护）
var pageCmdLastMs = 0;

function execCommand(msg) {
    var cmd = msg.cmd;
    var seq = msg.seq || 0;
    var executed = false;
    var failed = false;
    var v = currentView();
    if (!v) {
        // 放映已结束/尚未开始：没有可执行对象。按"无需执行"回执（ok=1），
        // 避免 loongpen 超时后回退 XTEST，把方向键投到 WPS 编辑器窗口。
        log('放映命令无放映视图，忽略:', cmd);
    } else if ((cmd === 'next' || cmd === 'prev')
               && Date.now() - pageCmdLastMs < PAGE_CMD_MIN_GAP_MS) {
        // 上一次换页动画还没走完：官方 JSAPI 不会像键盘那样忽略动画中的
        // 翻页请求，硬调会让 WPS 卡在"动画进行中"。丢弃并回执 ok=1，
        // 避免 loongpen 因超时再补发一次外部注入。
        log('翻页命令间隔过短，丢弃:', cmd, (Date.now() - pageCmdLastMs) + 'ms');
    } else {
        try {
            if (cmd === 'next') { v.Next(); executed = true; }
            else if (cmd === 'prev') { v.Previous(); executed = true; }
            else if (cmd === 'exit') { v.Exit(); executed = true; }
            else {
                log('未知放映命令:', cmd);
                executed = true;   // 未知命令无需重试
            }
            if (executed && (cmd === 'next' || cmd === 'prev'))
                pageCmdLastMs = Date.now();
        } catch (e) {
            failed = true;
            log('放映命令执行失败:', cmd, e && e.message);
        }
    }
    // 回执：ok=0 → loongpen 立即告警（不再回退旧通道，见 WpsBridge.h）
    post({ ev: 'ack', cmd: cmd, seq: seq, ok: failed ? 0 : 1 });
    if (executed) {
        // 官方 API 直接改页：立即补报页码，批注页切换更快
        schedulePageReport(null, 60);
        schedulePageReport(null, 220);
    }
}

// 长轮询循环：onload 里直接续接（不经过定时器，避免后台页面节流拖慢按钮）
var cmdLastErrMs = 0;
function cmdPollLoop() {
    try {
        var x = new XMLHttpRequest();
        x.open('GET', 'http://127.0.0.1:' + BRIDGE_PORT + '/cmd', true);
        x.timeout = 20000;          // 服务端 15s 无命令会回空对象 {} 并关闭，这里兜底
        x.onload = function () {
            var msg = null;
            try { msg = JSON.parse(x.responseText || '{}'); } catch (e) { }
            // **先续接长轮询，再执行命令**：Next/Previous/Exit 是同步 JSAPI
            // 调用，换页动画期间可能阻塞数百毫秒；若等执行完才重连，这段时间
            // 通道上没有等待者，下一次点击会因排队超时被误判为"加载项不可用"。
            cmdPollLoop();
            if (msg && msg.cmd) execCommand(msg);
        };
        x.onerror = x.ontimeout = function () {
            // 桥未启动（连接被拒）时快速连错 → 退避 1s；其它异常立即重连。
            // 注意：服务端挂起超时时回的是空对象（走 onload），不会走到这里。
            var now = Date.now();
            var wait = (now - cmdLastErrMs < 500) ? 1000 : 0;
            cmdLastErrMs = now;
            setTimeout(cmdPollLoop, wait);
        };
        x.send();
    } catch (e) {
        setTimeout(cmdPollLoop, 3000);
    }
}

/* ---------------------------------------------------------------------------
 * 放映态判定（三态）—— loongpen 侧放映状态的唯一语义来源
 *
 * 为什么必须由 WPS 自己回答：X11 窗口特征（WM 声明 FULLSCREEN / 客户区覆盖
 * ≥95%）在原理上**无法区分**"编辑窗口铺满整屏"与"真放映"——两者的窗口几何
 * 完全相同（实测：隐藏任务栏后最大化编辑窗口＝100% 覆盖，与放映无异）。
 * 只有 SlideShowWindow/View/Slide 这组 JSAPI 对象才是"WPS 正在放映"的直接证据。
 *
 * 返回值： 1 = 确认在放映 / 0 = 确认不在放映 / -1 = 本条未给出结论
 *
 * 判定规则（关键：**读不到 ≠ 不在放映**）：
 *   1 → 放映窗口存在，且至少一项交叉探针给出放映证据
 *   0 → 读 SlideShowWindow 成功且为空，或 View.State 明确为 Done（5），
 *       或放映窗口存在但**全部交叉探针都成功执行且均为否定**
 *  -1 → API 不可用 / 读放映窗口本身抛异常 / 放映窗口存在但交叉探针全部
 *       抛异常。此时 loongpen 沿用最近一次明确判定（不改变放映状态）——
 *       绝不能把"读不到"当成"不在放映"：那会在真放映中途误退场、清掉笔迹。
 *
 * 【现场验证项】放映中 show 应为 1、编辑态（含全屏/最大化）应为 0；
 *               若恒为 -1 说明该 WPS 版本的探针不可用，放映判定将失去来源
 *               （本版不再用窗口特征兜底，届时不会弹出侧边栏）。
 * ------------------------------------------------------------------------- */
function probeShow() {
    var a = app();
    if (!a) return -1;                            // JSAPI 未注入

    // `ActivePresentation` 在"没有打开的文档"时可能返回 null，也可能直接抛异常
    //（VBA 语义下即如此）。读取必须整体包在 try 内：本函数由 post() 在心跳与
    // 事件回调里无保护地调用，一旦异常逃逸会中断整条上报（表现为桥"离线"）。
    var pres = null;
    try {
        pres = a.ActivePresentation;
    } catch (e) {
        return -1;
    }
    if (!pres) return -1;                         // 无文档

    var win = null;
    try {
        win = pres.SlideShowWindow;
    } catch (e) {
        return -1;                                // 读取本身抛异常：无法判定
    }
    if (!win) return 0;                           // 读成功且为空 → 确认不在放映

    // 放映窗口存在 → 用交叉探针确认"在放映"。任何读不到的探针只记 unknown，
    // 绝不被当作"不在放映"的证据（见文件头判定规则）。
    var unknown = false;
    var view = null;
    try {
        view = win.View;
    } catch (e) {
        unknown = true;
    }
    if (view) {
        // 探针⓪（官方首选）：`SlideShowWindow.View.State`
        // 桌面加载项按官方对象模型返回 PpSlideShowState 数值枚举：
        //   1 Running / 2 Paused / 3 BlackScreen / 4 WhiteScreen → 放映中
        //   5 Done                                              → 放映已结束
        // WebOffice 在线版则返回字符串 'play' / 'edit' / 'masterView'。
        // 两种形态都兼容。这是 WPS 自己给出的**放映态语义**，比"读对象是否
        // 可读"的间接推断更权威；旧版读不到时抛异常或返回其它值，退回下面
        // ①~③的交叉探针，行为与改造前一致。
        try {
            var st = view.State;
            if (typeof st === 'number') {
                if (st >= 1 && st <= 4) return 1;
                if (st === 5) return 0;
            } else if (typeof st === 'string') {
                var sl = st.toLowerCase();
                if (sl === 'play') return 1;
                if (sl === 'edit' || sl === 'masterview') return 0;
            }
        } catch (e) {
            unknown = true;
        }
        // 探针①：放映视图下 Slide 可读且 SlideIndex ≥ 1
        try {
            var s = view.Slide;
            if (s && typeof s.SlideIndex === 'number' && s.SlideIndex > 0) return 1;
        } catch (e) {
            unknown = true;
        }
        // 探针②：放映视图下当前单击动画索引可读
        try {
            var n = view.GetClickIndex();
            if (typeof n === 'number' && n >= 0) return 1;
        } catch (e) {
            unknown = true;
        }
    }
    // 探针③：放映窗口为全屏态。MsoTriState 语义下真值可能是 true / -1 / 1
    try {
        var fs = win.IsFullScreen;
        if (fs === true || fs === -1 || fs === 1) return 1;
    } catch (e) {
        unknown = true;
    }

    // 全部探针成功执行且均为否定 → 确认不在放映（编辑态）；
    // 有任一探针读不到 → 本条未给出结论（由 loongpen 沿用既有判定）
    return unknown ? -1 : 0;
}

function xhrPost(url, body) {
    try {
        var x = new XMLHttpRequest();
        x.open('POST', url, true);
        x.setRequestHeader('Content-Type', 'text/plain');
        x.send(body);
    } catch (e) {
        log('XHR 发送失败:', e && e.message);
    }
}

function sendBeacon(url, body) {
    try {
        if (typeof navigator !== 'undefined' && navigator.sendBeacon) {
            navigator.sendBeacon(url, body);
            return;
        }
    } catch (e) { }
    xhrPost(url, body);
}

function post(obj) {
    // 每条上报都带上当下的放映态三态判定：loongpen 侧据此判定放映状态
    //（窗口特征区分不了"编辑态铺满整屏"与"真放映"，只有这个字段能）。
    // 探针兜底异常：post() 会被事件回调与定时器直接调用，异常逃逸会让本次
    // （以及后续同类）上报整条丢失；探针失败只表示"本条未给出结论"，按 -1 上报。
    if (typeof obj.show === 'undefined') {
        try {
            obj.show = probeShow();
        } catch (e) {
            obj.show = -1;
        }
    }
    // 总页数（Slides.Count）只在**放映会话内**上报。
    // 为什么：Slides.Count 与放映无关，文档打开着就能读到；若退出放映后
    // 心跳仍带 total，loongpen 侧 PageTracker::resetSession 刚复位的总页数
    //（0）会被 ≤1s 后的心跳立刻覆盖回 N，导致"退出后总页数已复位"的对外
    // 语义失效（查询值/信号与文档长期不一致）。
    // 判据必须是本次上报的放映态结论（obj.show）或有效页码，**不能用 playing**：
    // 事件通道不可用（该 WPS 版本无 ApiEvent）时收不到 SlideShowEnd，playing 会
    // 在退场后长期保持 true，心跳就会把已复位的总页数重新写回。
    if (typeof obj.total === 'undefined'
        && (obj.show === 1 || (typeof obj.page === 'number' && obj.page > 0))) {
        obj.total = readTotal();
    }
    var body = JSON.stringify(obj);
    var url = 'http://127.0.0.1:' + BRIDGE_PORT + '/event';
    try {
        if (typeof fetch === 'function') {
            // text/plain 属"简单请求"，不触发 CORS 预检；loongpen 端点回了
            // Access-Control-Allow-Origin，正常路径不会走到兜底分支。
            // 注意：若响应被拦（如右键 CSP），fetch 会 reject 而此时请求其实
            // 已送达 —— 兜底会再送一次。协议按"幂等"设计（上报的是页码/状态
            // 取值，不是增减量），重复无害，故此处不做去重。
            fetch(url, {
                method: 'POST',
                headers: { 'Content-Type': 'text/plain' },
                body: body
            }).then(function () { }, function () { sendBeacon(url, body); });
            return;
        }
    } catch (e) { }
    sendBeacon(url, body);
}

function poll() {
    try {
        var page = readPage();
        var now = Date.now();
        // 退场事件后放映窗口可能长期仍可读（不只是短暂未销毁）：这段时间仍能
        // 读到旧页。若照常上报，会把 loongpen 侧已复位的页码/放映态重新拉回
        // 放映中（轮询还会把旧页当成"新会话首屏"再发一次 begin）。因此退场后
        // 一直抑制旧页，直到收到新的 SlideShowBegin 才解除（见 showEnded）。
        // 事件通道不可用时不会收到 end，showEnded 恒为 false，轮询兜底不受影响。
        // 退场抑制的自愈路径：Begin 事件丢失时（部分 WPS 版本事件通道不完整），
        // 抑制会让整场放映都不再上报。只有读到**不同于退场时**的有效页码才解除
        // —— 退场后未销毁的窗口只会返回同一旧页，据此不会重现"假重进"。
        if (showEnded) {
            if (page > 0 && page !== endedPage) {
                showEnded = false;
                endedPage = -1;
                playing = true;
                lastPage = page;
                post({ ev: 'begin', page: page, playing: true, show: 1 });
                log('退场抑制中读到不同页码，判定新放映已开始:', page);
            }
        } else if (page !== lastPage) {
            // 页码变了 = 真实翻页。前进/后退/跳页/红外遥控/鼠标点击
            // 一律在此覆盖（WPS 内部如何触发与我们无关）。
            var firstOfShow = (lastPage < 0) && (page > 0);
            lastPage = page;
            post({
                ev: 'page', page: page, playing: playing,
                click: readClickIndex()
            });
            log('页码 ->', page);
            if (firstOfShow) {
                playing = true;
                post({ ev: 'begin', page: page, playing: true, show: 1 });
            }
        }

        if (now - lastBeatMs >= HEARTBEAT_MS) {
            lastBeatMs = now;
            var beat = {
                ev: 'heartbeat', page: lastPage, playing: playing,
                click: readClickIndex()
            };
            // 退场后窗口未销毁时，探针仍会把"窗口可读"判成放映（show=1），
            // 心跳若照常携带该值，接收端会在 ≤1s 内重新进入放映。退场期间
            // 心跳显式 show=0，与 end 事件保持一致。
            if (showEnded)
                beat.show = 0;
            post(beat);
        }
    } catch (e) {
        log('poll 异常:', e && e.message);
    }
}

/* 页码变化上报（事件驱动路径）
 *
 * 为什么需要它：300ms 轮询是兜底，真实翻页若只等轮询，最长有 300ms 的
 * "页码还没跟上"窗口 —— 这段时间里老师已经在写下一张，笔迹会落到旧页，
 * 且画面上短暂显示上一页的批注。事件路径把延迟降到几十毫秒。
 *
 * 一定以**读到的页码**为准：页内动画（SlideShowOnNext/OnPrevious、
 * SlideShowNextClick 也会触发）不改变 SlideIndex，因此读到的页码与 lastPage
 * 相同就不上报，loongpen 侧批注零变更。
 *
 * wn：VBA 语义下事件回调会带放映窗口参数（SlideShowNextSlide(Wn)）。
 * 有则直接读它的 View.Slide.SlideIndex（此时它已指向新页），没有则走全局
 * ActivePresentation。任何读不到都返回 -1，由下一次延迟/轮询重试。
 */
function reportPageIfChanged(wn) {
    // 退场后抑制期：退场前排定的延迟读页（SlideShowNextSlide 的 60/220ms）
    // 可能在 end 之后才执行，此时读到的是未销毁窗口里的旧页。若照常上报，
    // 接收端刚复位的会话会被拉回放映中。
    if (showEnded) return;
    var p = windowPage(wn);
    if (p <= 0) p = readPage();
    if (p > 0 && p !== lastPage) {
        lastPage = p;
        post({ ev: 'slideNext', page: p, playing: true, click: readClickIndexFor(wn) });
        log('页码 ->', p, '（事件）');
    }
}

function schedulePageReport(wn, delayMs) {
    setTimeout(function () { reportPageIfChanged(wn); }, delayMs);
}

// 注册全部演示事件，返回成功条数（0 = ApiEvent 尚未注入，可重试）
// 收到任何"放映中动作"事件都说明新一轮放映已经开始。若 Begin 事件丢失
//（部分 WPS 版本的事件通道不完整），退场抑制会永久按住页码/放映态上报，
// 整场放映再也不弹侧边栏 —— 这里据动作事件自行解除，避免必须重启 WPS。
function reviveIfEnded(tag) {
    if (!showEnded) return;
    showEnded = false;
    endedPage = -1;
    playing = true;
    log('退场抑制中收到放映事件，判定新一轮放映已开始:', tag);
}

function wireEvents(quiet) {
    var ok = 0;
    var failed = [];
    function reg(name, fn) {
        if (addEvent(name, fn))
            ok++;
        else
            failed.push(name);
    }

    reg('SlideShowBegin', function (wn) {
        playing = true;
        showEnded = false;                 // 新放映：解除退场抑制
        // 起始页优先从官方回调参数 SlideShowWindow 读（见 windowPage 注释），
        // 读不到再回退全局 ActivePresentation。
        var p = windowPage(wn);
        if (p <= 0) p = readPage();
        // 读到有效页码时同步 lastPage：begin 已带页码，随后的 300ms 轮询不应
        // 把它再当作一次"页码变化"（否则每次进入放映都会重复上报一次 begin）。
        lastPage = (p > 0) ? p : -1;
        // 显式携带放映态：此刻确定在放映，不依赖探针在窗口刚创建时能否读通
        post({ ev: 'begin', page: p, playing: true, show: 1 });
    });
    reg('SlideShowEnd', function () {
        playing = false;
        showEnded = true;
        // 先记录退场时仍可读的页：部分版本此刻窗口未销毁，之后轮询会持续读到
        // 这一页；只有读到**不同**的有效页码才可判定为新放映（见 poll）。
        endedPage = readPage();
        lastPage = -1;
        // 显式 0：官方语义"放映结束后"触发，但部分版本的放映窗口在此刻尚未
        // 销毁，探针仍会读到放映证据。若交给 probeShow 现场取值，会把退场当
        // 成"仍在放映"，接收端要等到下一次心跳才退出。
        post({ ev: 'end', playing: false, show: 0 });
    });
    reg('SlideShowNextSlide', function (wn) {
        reviveIfEnded('SlideShowNextSlide');
        // 真实翻页。**官方事件语义：本事件在"即将切换到下一张幻灯片之前"
        // 发生** —— 回调此刻 SlideIndex 仍指向上一页，立即读取会把旧页码当作
        // "翻页"上报。故延迟读取：60ms 取一次；切换动画较慢时 220ms 再取一次
        // （同页重复上报由 loongpen 侧 PageTracker 去重，重复无害）。
        schedulePageReport(wn, 60);
        schedulePageReport(wn, 220);
    });
    // 下一步 / 上一步操作（可能只是页内动画）。补上这两条是为了让"后退"
    // 和"事件先于轮询到达"的翻页也走事件路径：只有读到的页码真的变化才上报，
    // 页内动画不改页码 → 不上报，不会误切批注页。
    reg('SlideShowOnNext', function () {
        reviveIfEnded('SlideShowOnNext');
        schedulePageReport(null, 80);
    });
    reg('SlideShowOnPrevious', function () {
        reviveIfEnded('SlideShowOnPrevious');
        schedulePageReport(null, 80);
    });
    // 页内单击动画：物理页码不变，loongpen 侧据此明确"不切批注页"。
    // 官方加载项提供的是 SlideShowNextClick（回调带放映窗口与 Effect）；
    // SlideShowNextBuild 不在 WPS 加载项事件声明中，订阅它永远不会触发。
    reg('SlideShowNextClick', function (wn) {
        reviveIfEnded('SlideShowNextClick');
        // 官方回调签名 (SlideShowWindow, Effect)：页码优先取回调参数
        var p = windowPage(wn);
        if (p <= 0) p = readPage();
        post({
            ev: 'buildNext', page: p, playing: true,
            click: readClickIndexFor(wn)
        });
    });

    log('事件订阅成功数', ok + '/' + EVENT_NAMES.length);
    if (failed.length && !quiet)
        log('未注册的事件:', failed.join('、'));
    return ok;
}

function boot() {
    if (booted) return;
    booted = true;
    // 命令通道与 JSAPI 是否就绪无关：桥在 loongpen 进程里，先连上；
    // 命令到达时若放映视图读不到，execCommand 会按"无需执行"回执。
    if (!cmdStarted) {
        cmdStarted = true;
        cmdPollLoop();
    }
    var appTries = 0;
    var wireTries = 0;
    function attempt() {
        var a = app();
        if (!a) {
            appTries++;
            if (appTries < MAX_BOOT_TRIES) {
                setTimeout(attempt, 300);
                return;
            }
            // 超过快速重试窗口后不再放弃：老机器/冷启动时 WPS 注入 JSAPI 可能
            // 晚于 30s，一旦放弃，本次会话的页码桥就永久失效（批注不再跟页）。
            // 改为每 2s 慢速重试，只在首次进入慢速阶段时打一条日志。
            if (appTries === MAX_BOOT_TRIES)
                log('暂未取得 WPS JSAPI（Application 不可用），转入 2s 慢速重试');
            setTimeout(attempt, 2000);
            return;
        }
        // Application 已就绪但 ApiEvent 可能尚未注入（WPS 冷启动的时序差异）。
        // 注册失败时继续慢速重试；轮询同时照常启动，页码桥不依赖事件通道。
        if (!eventsWired) {
            if (wireEvents(wireTries > MAX_WIRE_TRIES) > 0) {
                eventsWired = true;
            } else if (wireTries < MAX_WIRE_TRIES) {
                wireTries++;
                setTimeout(attempt, 2000);
            } else {
                // 60s 后仍未注入 ApiEvent：不再高频重试，但**不放弃** ——
                // 放慢到 10s 一次（静默），晚注入/慢启动的机器也能恢复事件通道。
                // 旧实现此处直接停止调度，本次会话事件通道永久缺失。
                wireTries++;
                if (wireTries === MAX_WIRE_TRIES + 1)
                    log('事件通道长时间未就绪，转 10s 慢速重试');
                setTimeout(attempt, 10000);
            }
        }
        if (!timer) timer = setInterval(poll, POLL_MS);
        poll();
    }
    attempt();
}

/* ---------------------- WPS 功能区回调（全局函数） ---------------------- */

// 功能区 onLoad 回调。签名与官方文档一致（OnAddinLoad(ribbonUI)）；
// 本加载项不刷新功能区，故不保存 ribbonUI。
function OnAddinLoad(ribbonUI) {
    boot();          // 功能区加载即启动，保证放映前桥已就绪
    return true;
}

// 隐藏本加载项的选项卡：老师不应在 WPS 里看到多余入口
function OnGetTabVisible() {
    return false;
}
function OnBridgeStatusEnabled() {
    return true;
}
function OnBridgeStatusAction() {
    log('页码桥端口', BRIDGE_PORT, '当前页码', readPage(),
        '总页数', readTotal(), '放映判定', probeShow());
}

/* 显式把功能区回调挂到 window。
 *
 * 为什么需要：WPS 解析 ribbon.xml 时按**名字**在加载项网页的全局作用域里查找
 * 回调。顶层 function 声明在普通 script 里本来就会成为 window 属性，但若某版本
 * WPS 把 main.js 以模块（type=module）或包装函数的方式执行，声明只落在局部
 * 作用域，查找就会抛 "ReferenceError: OnAddinLoad is not defined"（教育版会弹
 * 错误框）。显式赋值让两种执行方式都能被找到，成本为零。
 * 非浏览器环境（离线单元测试注入的 vm 上下文）没有 window，忽略即可。 */
try {
    if (typeof window !== 'undefined') {
        window.OnAddinLoad = OnAddinLoad;
        window.OnGetTabVisible = OnGetTabVisible;
        window.OnBridgeStatusEnabled = OnBridgeStatusEnabled;
        window.OnBridgeStatusAction = OnBridgeStatusAction;
    }
} catch (e) { /* 忽略：不影响其它逻辑 */ }

// 加载项网页（index.html）引入本文件后立即执行；这里启动一次，
// 不依赖功能区 onLoad 的调用时机（两者都会进 boot()，内有幂等保护）
boot();
