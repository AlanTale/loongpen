/* ============================================================================
 * lp-wps-addon-sim.js —— WPS 加载项 main.js 的行为验证（离线，不依赖 WPS）
 *
 * 为什么需要它：真机上 main.js 跑在 WPS 内置 Chromium 里，开发机没有 WPS，
 * 无法看到它是否按协议发出事件。本脚本用 Node 的 vm 构造一套 WPS JSAPI
 * 桩（Application / ActivePresentation / SlideShowWindow / View / ApiEvent），
 * 把 packaging/wps-addon/main.js **原样加载**，拦截 fetch/XHR，逐条断言它
 * 发出的 JSON 是否满足 src/wps/WpsBridge.h 的协议：
 *   ev / page / total / click / playing / show，POST 到 127.0.0.1:39674/event。
 *
 * 覆盖场景：
 *   A  编辑态心跳：show=0、page=-1、不携带 total
 *   B  进入放映（SlideShowBegin）：show=1、真实起始页、total=Slides.Count
 *   C  真实翻页（SlideShowNextSlide 先于切换触发）：延迟读到新页并上报
 *   D  页内单击动画（SlideShowNextClick，官方事件）：只发 buildNext，不产生页码变更
 *   E  放映中心跳带 total
 *   F  退出放映：playing=false、show=0，后续心跳不再携带 total
 *   G  探针：State 数值枚举 / 字符串兼容 / 读不到 → -1
 *   H  ApiEvent 不可用时的降级：不崩溃，轮询心跳照常送达
 *   I  离线包结构：index.html 存在、同步引入 main.js、回调挂在 window、manifest.xml
 *   J  退场后放映窗口尚未销毁：不得靠轮询/心跳假重进
 *   K  Application 已就绪但 ApiEvent 晚注入：事件注册自动重试
 *
 * 【事件名依据】官方 WPS 加载项声明包 wpp-jsapi-declare 的 WppApiEvent：
 *   SlideShowBegin / SlideShowEnd / SlideShowNextSlide / SlideShowOnNext /
 *   SlideShowOnPrevious / SlideShowNextClick。
 *   VBA 专有的 SlideShowNextBuild **不在其中**，本桩不再模拟它。
 *
 * 用法（开发机 Windows，Node ≥ 18）：
 *   node .trae/test/lp-wps-addon-sim.js
 * ==========================================================================*/
'use strict';

const fs = require('fs');
const vm = require('vm');
const path = require('path');

const ADDON = path.join(__dirname, '..', '..', 'loongpen', 'packaging', 'wps-addon', 'main.js');
const ADDON_HTML = path.join(__dirname, '..', '..', 'loongpen', 'packaging', 'wps-addon', 'index.html');
const ADDON_MANIFEST = path.join(__dirname, '..', '..', 'loongpen', 'packaging', 'wps-addon', 'manifest.xml');
const PORT = 39674;

let pass = 0;
let fail = 0;
function ok(cond, msg) {
    if (cond) { pass++; console.log('[OK] ' + msg); }
    else { fail++; console.log('[NG] ' + msg); }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// 模拟 WPS 运行时状态（测试用例直接改这些字段）
const st = {
    jsapi: true,        // WPS 是否已注入 Application
    apiEvent: true,     // 该版本是否提供 ApiEvent
    show: false,        // 是否处于放映态
    page: -1,           // 物理页页码（1 起）
    total: 20,          // Slides.Count
    click: 0,           // GetClickIndex
    broken: false,      // 读取放映窗口时抛异常（探针 -1 场景）
    cmdThrows: false,   // 放映命令（Next/Previous/Exit）抛异常
    noDoc: false        // 未打开任何文档：ActivePresentation 读取抛异常
};

const handlers = {};    // 事件名 → main.js 注册的回调
const sent = [];        // 拦截到的上报：{url, ct, body}
const logs = [];
const viewCalls = [];   // 放映命令（Next/Previous/Exit）调用记录

// 命令通道（GET /cmd 长轮询）桩：命令队列 + 挂起中的请求。
// 首个 ctx 在 boot() 里就发起了长轮询；测试用例 push 一条命令即可驱动它。
let cmdEnabled = true;
const cmdQueue = [];
const cmdWaiters = [];
function pumpCmd() {
    while (cmdEnabled && cmdQueue.length && cmdWaiters.length) {
        const w = cmdWaiters.shift();
        const c = cmdQueue.shift();
        w.responseText = JSON.stringify(c);
        setTimeout(() => { if (w.onload) w.onload(); }, 0);
    }
}

function makeApp() {
    const view = {
        get State() {
            if (st.broken) throw new Error('state unavailable');
            if (st.stateOverride !== undefined) return st.stateOverride;
            // 桌面加载项真实返回值：PpSlideShowState 数值枚举
            // （1 Running / 2 Paused / 3 BlackScreen / 4 WhiteScreen / 5 Done）
            return st.show ? 1 : 5;
        },
        get Slide() {
            if (st.broken || !st.show || st.page < 1) throw new Error('no slide');
            return { SlideIndex: st.page };
        },
        GetClickIndex() {
            if (st.broken) throw new Error('no click index');
            return st.click;
        },
        // 官方 SlideShowView 放映控制方法（命令通道使用）
        Next() {
            viewCalls.push('Next');
            if (st.cmdThrows) throw new Error('next failed');
            st.page += 1;
        },
        Previous() {
            viewCalls.push('Previous');
            if (st.cmdThrows) throw new Error('previous failed');
            st.page = Math.max(1, st.page - 1);
        },
        Exit() {
            viewCalls.push('Exit');
            if (st.cmdThrows) throw new Error('exit failed');
            st.show = false;
        }
    };
    const win = {
        get View() { return view; },
        get IsFullScreen() { return st.show; }
    };
    const app = {
        get ActivePresentation() {
            if (!st.jsapi) throw new Error('no jsapi');
            // 官方 VBA 语义：没有打开的文档时读取 ActivePresentation 可能抛异常
            if (st.noDoc) throw new Error('no document');
            return {
                get SlideShowWindow() {
                    if (st.broken) throw new Error('window read failed');
                    return st.show ? win : null;   // 编辑态：读成功且为空
                },
                Slides: { get Count() { return st.total; } }
            };
        }
    };
    if (st.apiEvent) {
        app.ApiEvent = {
            AddApiEventListener(name, fn) { handlers[name] = fn; return true; }
        };
    }
    return app;
}

function makeContext(record, opts) {
    opts = opts || {};
    const context = {
        console: {
            log: (...a) => { record.push(a.join(' ')); },
            info: (...a) => { record.push(a.join(' ')); },
            warn: (...a) => { record.push(a.join(' ')); },
            error: (...a) => { record.push(a.join(' ')); }
        },
        navigator: {},
        // vm 上下文只有 ECMAScript 内建，浏览器定时器需显式注入
        setTimeout: setTimeout,
        clearTimeout: clearTimeout,
        setInterval: setInterval,
        clearInterval: clearInterval,
        fetch: (url, opts) => {
            sent.push({ url, ct: (opts.headers || {})['Content-Type'], body: JSON.parse(opts.body) });
            return Promise.resolve({ ok: true, text: () => Promise.resolve('ok') });
        },
        XMLHttpRequest: function () {
            const self = this;
            self.open = (m, u) => { self._method = m; self._url = u; };
            self.setRequestHeader = () => {};
            self.send = (b) => {
                if (self._method === 'GET') {
                    // 命令长轮询：无命令时保持挂起（真实桥 15s 静默关闭后重连）
                    if (!cmdEnabled) return;
                    cmdWaiters.push(self);
                    pumpCmd();
                    return;
                }
                sent.push({ url: 'xhr', body: b ? JSON.parse(b) : {} });
            };
        }
    };
    // 官方类型声明：window.Application 与 window.wps 都是同一个合并根对象。
    // opts.onlyWps 模拟"只注入 window.wps、未暴露 window.Application"的版本，
    // 用于验证 main.js 的根对象兜底（见「L」用例）。
    if (!opts.onlyWps) {
        Object.defineProperty(context, 'Application', {
            get: () => (st.jsapi ? makeApp() : undefined),
            configurable: true
        });
    }
    Object.defineProperty(context, 'wps', {
        get: () => (st.jsapi ? makeApp() : undefined),
        configurable: true
    });
    vm.createContext(context);
    // 模拟浏览器全局：window 指向全局对象。WPS 的功能区回调按名字在
    // window 上查找，main.js 末尾会显式挂载（见「I」用例）。
    context.window = context;
    return context;
}

async function loadAddon(record, opts) {
    const ctx = makeContext(record, opts);
    const src = fs.readFileSync(ADDON, 'utf8');
    vm.runInContext(src, ctx, { filename: ADDON });
    return ctx;
}

function sinceAll(n) {
    return sent.slice(n);
}
function since(n, ev) {
    return sinceAll(n).filter((s) => s.body.ev === ev);
}

(async () => {
    console.log('加载项文件：' + ADDON);
    const ctx = await loadAddon(logs);
    await sleep(450);

    // ---- A 编辑态心跳 ----
    ok(logs.some((l) => l.indexOf('事件订阅成功数 6/6') >= 0),
        'A 事件订阅成功数 6/6（官方声明的六类放映事件均注册成功）');
    const hbIdle = since(0, 'heartbeat');
    ok(hbIdle.length >= 1, 'A 编辑态已发出心跳（桥在线凭据）');
    if (hbIdle.length) {
        const b = hbIdle[0];
        ok(b.url === 'http://127.0.0.1:' + PORT + '/event', 'A 上报地址为 127.0.0.1:' + PORT + '/event');
        ok(b.ct === 'text/plain', 'A 使用简单请求 Content-Type:text/plain（不触发 CORS 预检）');
        ok(b.body.show === 0, 'A 编辑态 show=0（闸门可据此否决全屏误判）');
        ok(b.body.page === -1 && b.body.playing === false, 'A 编辑态 page=-1、playing=false');
        ok(!('total' in b.body), 'A 编辑态心跳不携带 total（避免退出后总页数被覆盖）');
    }

    // ---- N 命令通道：侧边栏上一页/下一页/退出 ----
    // 现场缺陷（按钮点不动）的修复点：命令改由 WPS 进程内的加载项用官方
    // JSAPI 执行，外部不再注入键盘事件。这里验证协议闭环：命令 → 官方方法
    // → 回执 → 补报页码，以及"无放映视图/执行抛异常"时不误报成功。
    console.log('---- N 命令通道：官方 JSAPI 执行 next/prev/exit 并回执 ----');
    st.show = true; st.page = 3;
    await sleep(350);                 // 让首个长轮询挂起就绪
    viewCalls.length = 0;

    // N1 下一页
    let markN = sent.length;
    cmdQueue.push({ cmd: 'next', seq: 11 });
    pumpCmd();
    await sleep(150);
    ok(viewCalls.indexOf('Next') >= 0, 'N1 next 由加载项调用 View.Next() 执行');
    let ackN = since(markN, 'ack');
    ok(ackN.length >= 1 && ackN[0].body.seq === 11 && ackN[0].body.ok === 1,
        'N1 执行后回执 ack(seq=11, ok=1)');
    ok(sinceAll(markN).some((s) => s.body.page === 4),
        'N1 执行后补报新页码 4（批注页及时切换）');

    // N2 上一页（等过连点冷却，确保是"正常单击"路径）
    await sleep(400);
    markN = sent.length;
    cmdQueue.push({ cmd: 'prev', seq: 12 });
    pumpCmd();
    await sleep(150);
    ok(viewCalls.indexOf('Previous') >= 0, 'N2 prev 由加载项调用 View.Previous() 执行');
    ok(since(markN, 'ack').some((s) => s.body.seq === 12 && s.body.ok === 1),
        'N2 执行后回执 ack(seq=12, ok=1)');

    // N3 退出放映
    markN = sent.length;
    cmdQueue.push({ cmd: 'exit', seq: 13 });
    pumpCmd();
    await sleep(150);
    ok(viewCalls.indexOf('Exit') >= 0, 'N3 exit 由加载项调用 View.Exit() 执行');
    ok(since(markN, 'ack').some((s) => s.body.seq === 13 && s.body.ok === 1),
        'N3 执行后回执 ack(seq=13, ok=1)');

    // N4 命令执行抛异常：必须回执 ok=0（loongpen 据此告警，但不得回退注入）
    st.show = true; st.page = 3; st.cmdThrows = true;
    await sleep(400);
    markN = sent.length;
    cmdQueue.push({ cmd: 'next', seq: 14 });
    pumpCmd();
    await sleep(150);
    ok(since(markN, 'ack').some((s) => s.body.seq === 14 && s.body.ok === 0),
        'N4 官方方法抛异常时回执 ok=0（供上层告警，不得回退键盘注入）');
    const pageAfterFail = st.page;
    ok(pageAfterFail === 3, 'N4 执行失败不改页码（不产生错误翻页）');
    st.cmdThrows = false;

    // N5 无放映视图（放映已结束）：不执行、但仍回执 ok=1，避免回退 XTEST
    //    把方向键投到 WPS 编辑器窗口
    st.show = false;
    viewCalls.length = 0;
    await sleep(400);
    markN = sent.length;
    cmdQueue.push({ cmd: 'next', seq: 15 });
    pumpCmd();
    await sleep(150);
    ok(viewCalls.length === 0, 'N5 无放映视图时不调用任何官方方法');
    ok(since(markN, 'ack').some((s) => s.body.seq === 15 && s.body.ok === 1),
        'N5 无放映视图回执 ok=1（无需回退旧通道）');

    // N6 连点保护：350ms 内的第二次翻页必须丢弃
    //   现场缺陷二：换页动画未走完时再调 Next/Previous，可能让 WPS 停在
    //   "动画进行中"（与外部注入键盘同一后果）。被丢弃的命令仍回执 ok=1，
    //   避免 loongpen 因超时再补发一次外部注入。
    st.show = true; st.page = 10;
    await sleep(400);
    viewCalls.length = 0;
    markN = sent.length;
    cmdQueue.push({ cmd: 'next', seq: 16 });
    pumpCmd();
    await sleep(60);
    cmdQueue.push({ cmd: 'prev', seq: 17 });
    pumpCmd();
    await sleep(180);
    ok(viewCalls.filter((c) => c === 'Next').length === 1
        && viewCalls.indexOf('Previous') < 0,
        'N6 冷却期内的第二次翻页被丢弃（不在动画中途调用官方方法）');
    ok(since(markN, 'ack').some((s) => s.body.seq === 17 && s.body.ok === 1),
        'N6 被丢弃的命令仍回执 ok=1（不触发上层重试/补发）');
    ok(st.page === 11, 'N6 冷却期内只前进一页（未发生连翻两页）');
    await sleep(400);
    st.show = false; st.page = -1;
    await sleep(120);

    // ---- B 进入放映 ----
    const markB = sent.length;
    st.show = true; st.page = 1;
    ok(typeof handlers.SlideShowBegin === 'function', 'B 已订阅 SlideShowBegin');
    if (handlers.SlideShowBegin) handlers.SlideShowBegin();
    await sleep(80);
    const begin = since(markB, 'begin');
    ok(begin.length >= 1, 'B 进入放映发出 begin 事件');
    if (begin.length) {
        const b = begin[0].body;
        ok(b.page === 1 && b.show === 1 && b.total === 20 && b.playing === true,
            'B begin 携带 page=1 / show=1 / total=20 / playing=true');
    }
    // begin 事件已带页码，lastPage 同步后轮询不应再把它当成"页码变化"并重发 begin
    await sleep(400);
    ok(since(markB, 'begin').length === 1,
        'B 进入放映后轮询不重复上报 begin（begin 已同步 lastPage）');

    // ---- C 真实翻页（事件先于切换触发，延迟读页） ----
    const markC = sent.length;
    ok(typeof handlers.SlideShowNextSlide === 'function', 'C 已订阅 SlideShowNextSlide');
    if (handlers.SlideShowNextSlide) handlers.SlideShowNextSlide(null);
    st.page = 2;                       // 切换完成
    await sleep(320);
    const next = since(markC, 'slideNext');
    const pageEv = since(markC, 'page');
    const reached2 = sinceAll(markC).filter((s) => s.body.page === 2);
    // 事件路径（60/220ms 延迟读页）与 300ms 轮询互为兜底：谁先到取决于 poll
    // 相位，两者都合法；这里断言"新页码已按协议送达且值正确"。
    ok(reached2.length >= 1,
        'C 翻页后新页码 2 被上报（事件路径 ' + next.length + ' 条 / 轮询路径 '
        + pageEv.length + ' 条）');
    ok(reached2.every((s) => s.body.page === 2), 'C 延迟两次读页未产生错误页码');

    // ---- D 页内单击动画（不翻页） ----
    const markD = sent.length;
    st.click = 3;
    ok(typeof handlers.SlideShowNextClick === 'function',
        'D 已订阅 SlideShowNextClick（官方加载项的页内动画事件）');
    if (handlers.SlideShowNextClick) handlers.SlideShowNextClick(null, null);
    await sleep(60);
    const build = since(markD, 'buildNext');
    ok(build.length === 1 && build[0].body.page === 2 && build[0].body.click === 3,
        'D 页内动画上报 buildNext（page=2 不变、click=3）');
    await sleep(400);
    ok(since(markD, 'page').length === 0 && since(markD, 'slideNext').length === 0,
        'D 页内动画不产生任何页码变更事件（批注不会误切页）');

    // ---- E 放映中心跳 ----
    await sleep(900);
    const hbPlay = since(markD, 'heartbeat').pop();
    ok(!!hbPlay && hbPlay.body.page === 2 && hbPlay.body.total === 20
        && hbPlay.body.show === 1 && hbPlay.body.playing === true,
        'E 放映中心跳携带 page=2 / total=20 / show=1 / playing=true');

    // ---- F 退出放映（真实时序：放映窗口先消失，再收到退场事件） ----
    const markF = sent.length;
    ok(typeof handlers.SlideShowEnd === 'function', 'F 已订阅 SlideShowEnd');
    st.show = false; st.page = -1;
    if (handlers.SlideShowEnd) handlers.SlideShowEnd();
    await sleep(100);
    const end = since(markF, 'end');
    if (end.length !== 1 || end[0].body.playing !== false || end[0].body.show !== 0)
        console.log('    end 实际上报：' + JSON.stringify(end.map((s) => s.body)));
    ok(end.length === 1 && end[0].body.playing === false && end[0].body.show === 0,
        'F 退场事件 playing=false / show=0（窗口已消失）');
    await sleep(1200);
    const hbAfter = since(markF, 'heartbeat').pop();
    ok(!!hbAfter && hbAfter.body.playing === false && hbAfter.body.show === 0
        && !('total' in hbAfter.body),
        'F 退出后心跳恢复 page=-1/show=0 且不再携带 total');

    // ---- G 放映态探针（官方 State 为数值枚举，同时兼容字符串） ----
    ok(ctx.probeShow() === 0, 'G 编辑态（放映窗口为空）探针返回 0');
    st.show = true; st.page = 4;
    ok(ctx.probeShow() === 1, 'G 放映态（State=1 Running）探针返回 1');
    st.stateOverride = 3;
    ok(ctx.probeShow() === 1, 'G State=3 黑屏仍算放映 → 1');
    st.stateOverride = 5;
    ok(ctx.probeShow() === 0, 'G State=5 Done → 0（放映已结束）');
    st.stateOverride = 'play';
    ok(ctx.probeShow() === 1, 'G 兼容 WebOffice 字符串 State=play');
    delete st.stateOverride;
    st.broken = true;
    ok(ctx.probeShow() === -1, 'G 读取失败时探针返回 -1（不得误判为“未放映”）');
    st.broken = false; st.show = false; st.page = -1;

    // ---- J 退场后放映窗口尚未销毁（版本时序差异） ----
    // 现象：部分 WPS 版本的 SlideShowEnd 回调早于放映窗口销毁，此刻探针仍能
    // 读到旧页/放映证据。若轮询照常上报，接收端会被"假重进"拉回放映中。
    // 本加载项在退场后 2s 内抑制旧页上报，并让心跳显式 show=0。
    console.log('---- J 退场后窗口未销毁：不得假重进 ----');
    const markJ = sent.length;
    st.show = true; st.page = 4;
    if (handlers.SlideShowEnd) handlers.SlideShowEnd();
    await sleep(1600);
    const jEnd = since(markJ, 'end');
    const jBegin = since(markJ, 'begin');
    const jPage4 = sinceAll(markJ).filter((s) => s.body.page === 4);
    const jBeat = since(markJ, 'heartbeat').pop();
    ok(jEnd.length === 1 && jEnd[0].body.show === 0,
        'J 退场事件显式 show=0（窗口仍可读也不误报放映）');
    ok(jBegin.length === 0, 'J 抑制期内不重新上报 begin（不假重进）');
    ok(jPage4.length === 0, 'J 抑制期内不上报旧页 page=4');
    ok(!!jBeat && jBeat.body.show === 0 && jBeat.body.page === -1,
        'J 抑制期内心跳仍显式 show=0 / page=-1（接收端保持已退出状态）');

    // ---- J2 退场后窗口**长期**可读：抑制必须持续到新的 begin ----
    // 旧实现按"退场后 2s"定时抑制；若放映窗口超过 2s 仍可读（部分 WPS 版本
    // 直到文档关闭才释放），2s 后轮询会把旧页当成新会话首屏，造成假重进。
    await sleep(1800);                 // 累计 > 2s（覆盖旧实现的时间窗）
    const j2Begin = since(markJ, 'begin');
    const j2Page4 = sinceAll(markJ).filter((s) => s.body.page === 4);
    const j2Beat = since(markJ, 'heartbeat').pop();
    ok(j2Begin.length === 0 && j2Page4.length === 0,
        'J2 超过 2s 后仍不上报 begin / 旧页（抑制是事件驱动而非定时）');
    ok(!!j2Beat && j2Beat.body.show === 0 && j2Beat.body.page === -1,
        'J2 超过 2s 后心跳仍为 show=0 / page=-1');

    // ---- J3 新放映由 SlideShowBegin 解除抑制 ----
    st.page = 1;
    const markJ3 = sent.length;
    if (handlers.SlideShowBegin) handlers.SlideShowBegin(null);
    await sleep(80);
    const j3Begin = since(markJ3, 'begin');
    ok(j3Begin.length === 1 && j3Begin[0].body.page === 1 && j3Begin[0].body.show === 1,
        'J3 新的 SlideShowBegin 解除抑制并正常上报起始页');
    if (handlers.SlideShowEnd) handlers.SlideShowEnd();
    st.show = false; st.page = -1;
    await sleep(100);

    ctx.clearInterval(ctx.timer);
    await sleep(50);

    // ---- H ApiEvent 不可用时的降级 ----
    console.log('---- H 降级：该 WPS 版本无 ApiEvent ----');
    st.apiEvent = false;
    const logs2 = [];
    const sentBefore = sent.length;
    const ctx2 = await loadAddon(logs2);
    await sleep(600);
    ok(logs2.some((l) => l.indexOf('未注册的事件') >= 0),
        'H 事件注册失败被汇总记录（未抛异常）');
    ok(sent.slice(sentBefore).some((s) => s.body.ev === 'heartbeat'),
        'H 无事件通道时轮询心跳仍然送达（页码桥不依赖事件）');
    ctx2.clearInterval(ctx2.timer);

    // ---- H2 无事件通道退场：心跳不得把总页数写回 ----
    // 无 ApiEvent 时收不到 SlideShowEnd，内部 playing 会残留为 true。若 total
    // 仍按 playing 判定，退场后的心跳会把 PageTracker::resetSession 刚复位的
    // 总页数（0）在 1s 内写回 N —— 因此 total 判据必须是"放映态结论或有效页码"。
    console.log('---- H2 无事件通道退场：总页数不得被心跳写回 ----');
    const logsH2 = [];
    const sentH2 = sent.length;
    const ctxH2 = await loadAddon(logsH2);
    st.show = true; st.page = 1;
    await sleep(500);
    ok(sent.slice(sentH2).some((s) => s.body.ev === 'begin' && s.body.total === 20),
        'H2 进入放映后 begin 携带 total=20（总页数来源仍可用）');
    st.show = false; st.page = -1;
    const markH2Exit = sent.length;
    await sleep(1300);
    const hbH2 = sent.slice(markH2Exit).filter((s) => s.body.ev === 'heartbeat');
    ok(hbH2.length >= 1 && hbH2.every((s) => !('total' in s.body)),
        'H2 退场后心跳不再携带 total（playing 残留不得复活总页数）');
    ctxH2.clearInterval(ctxH2.timer);

    // ---- K ApiEvent 晚于 Application 注入：事件注册自动重试 ----
    // WPS 冷启动时 Application 可能先可用、ApiEvent 稍后才注入。旧实现只注册
    // 一次，失败后事件通道永久缺失；现在应每 2s 重试直至成功。
    console.log('---- K ApiEvent 晚注入：事件注册重试 ----');
    const logs3 = [];
    const sentK = sent.length;
    const ctx3 = await loadAddon(logs3);
    await sleep(300);                     // 首次注册应失败
    ok(logs3.some((l) => l.indexOf('事件订阅成功数 0/6') >= 0),
        'K 首次注册失败被记录（0/6）');
    st.apiEvent = true;                   // ApiEvent 就绪
    await sleep(2300);                    // 等待 2s 重试节拍
    ok(logs3.some((l) => l.indexOf('事件订阅成功数 6/6') >= 0),
        'K ApiEvent 就绪后重试注册成功（6/6）');
    ok(sent.slice(sentK).some((s) => s.body.ev === 'heartbeat'),
        'K 重试期间轮询心跳始终送达（桥不因事件未就绪而中断）');
    ctx3.clearInterval(ctx3.timer);

    // ---- L 只注入 window.wps（官方声明中它就是合并后的根对象） ----
    // 官方 index.d.ts：declare const wps: WPSMergedRoot（与 Application 同构），
    // 并没有 wps.Application 这一层。只认 window.Application / wps.Application
    // 的旧实现会把这类版本误判成"JSAPI 未注入"，桥永不连通。
    console.log('---- L 只注入 window.wps：根对象兜底 ----');
    st.apiEvent = true;
    const logsL = [];
    const sentL = sent.length;
    const ctxL = await loadAddon(logsL, { onlyWps: true });
    await sleep(450);
    ok(ctxL.app() !== null, 'L app() 从 window.wps 本体取得根对象');
    ok(logsL.some((l) => l.indexOf('事件订阅成功数 6/6') >= 0),
        'L 仅 window.wps 时事件仍全部注册（6/6）');
    ok(sent.slice(sentL).some((s) => s.body.ev === 'heartbeat'),
        'L 仅 window.wps 时心跳仍送达（桥在线）');
    ctxL.clearInterval(ctxL.timer);

    // ---- M 没有打开文档：ActivePresentation 抛异常，不得中断上报 ----
    // VBA 语义下无文档时读取 ActivePresentation 会抛异常。post() 在心跳与事件
    // 回调里无保护地调用探针，异常逃逸会让整条上报丢失（表现为桥"离线"）。
    console.log('---- M 无文档：探针异常不得阻断心跳 ----');
    st.noDoc = true;
    const logsM = [];
    const sentM = sent.length;
    const ctxM = await loadAddon(logsM);
    await sleep(1300);
    const hbM = sent.slice(sentM).filter((s) => s.body.ev === 'heartbeat');
    ok(hbM.length >= 1, 'M 无文档时心跳仍然送达（探针异常被兜底）');
    ok(hbM.length >= 1 && hbM[0].body.show === -1,
        'M 无文档时 show=-1（本条未给出结论，不误判放映态）');
    ok(!logsM.some((l) => l.indexOf('poll 异常') >= 0),
        'M 无文档时轮询不产生异常日志');
    ctxM.clearInterval(ctxM.timer);
    st.noDoc = false;

    // ---- B2 起始页优先取官方回调参数 SlideShowWindow ----
    // 官方声明 SlideShowBegin 的回调参数是 SlideShowWindow。事件瞬间全局
    // ActivePresentation 可能仍指向别的/旧状态，回调参数才是本次放映窗口。
    console.log('---- B2 begin 使用回调参数读起始页 ----');
    st.show = true;
    st.page = 1;                          // 全局读到旧页，用于制造差异
    const wn5 = {
        View: {
            get Slide() { return { SlideIndex: 5 }; },
            GetClickIndex() { return 2; }
        }
    };
    const markB2 = sent.length;
    handlers.SlideShowBegin(wn5);
    await sleep(50);
    const beginB2 = since(markB2, 'begin')[0];
    ok(!!beginB2 && beginB2.body.page === 5,
        'B2 begin 起始页取回调参数的 5（不采用全局旧页 1）');
    if (handlers.SlideShowEnd) handlers.SlideShowEnd(0);
    st.show = false;
    st.page = -1;
    await sleep(100);

    // ---- I 离线包结构与功能区回调的全局可见性 ----
    // 现场故障（麒麟 WPS 12.x）：只部署 main.js + ribbon.xml、缺 index.html 时，
    // WPS 打不开入口网页 → main.js 根本不执行 → ribbon 回调查找失败，报
    // "ReferenceError: OnAddinLoad is not defined"（教育版弹框、标准版静默），
    // 页码桥永不连通。这里把该约束固化成回归断言。
    console.log('---- I 入口网页与回调全局可见性 ----');
    const html = fs.readFileSync(ADDON_HTML, 'utf8');
    const mainTag = /<script[^>]*src\s*=\s*["'](?:\.\/)?main\.js["'][^>]*>/.exec(html);
    ok(!!mainTag, 'I index.html 同目录引入 main.js');
    // 异步/模块方式引入会让 WPS 解析 ribbon.xml 时回调还不存在
    ok(!!mainTag && !/type\s*=\s*["']module["']/.test(mainTag[0])
        && !/\b(defer|async)\b/.test(mainTag[0]),
        'I main.js 以普通同步 script 引入（非 module/defer/async）');
    for (const name of ['OnAddinLoad', 'OnGetTabVisible',
                        'OnBridgeStatusEnabled', 'OnBridgeStatusAction']) {
        ok(typeof ctx.window[name] === 'function',
            'I 功能区回调 ' + name + ' 已挂到 window（WPS 按名字查找）');
    }
    ok(logs.some((l) => l.indexOf('事件订阅成功数') >= 0),
        'I 页面加载即自动启动（不依赖功能区 onLoad 的调用时机）');
    // manifest.xml：官方模板的加载项清单（ApiVersion/Name/Description）
    const manifest = fs.readFileSync(ADDON_MANIFEST, 'utf8');
    ok(/<Name>\s*loongpen\s*<\/Name>/.test(manifest),
        'I manifest.xml 存在且 Name=loongpen（官方加载项清单）');
    ok(/<ApiVersion>/.test(manifest), 'I manifest.xml 含 ApiVersion');

    console.log('');
    cmdEnabled = false;   // 停止命令长轮询桩，避免挂起请求影响进程退出
    console.log('RESULT: PASS=' + pass + ' FAIL=' + fail);
    process.exit(fail === 0 ? 0 : 1);
})().catch((e) => {
    console.error('测试异常：', e);
    process.exit(2);
});
