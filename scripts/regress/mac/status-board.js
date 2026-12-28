// The Air's status board: what a run is doing, on the desktop behind every window.
//   osascript -l JavaScript status-board.js <~/.cache/dusk-regress> <run>
// The run is the name of its folder there. Its feed, board/<run>.feed, holds the
// run's output, each line behind the epoch second it came at, plus a "commit <sha>"
// and a "plan <step>..." line. The progress of the scenarios comes from the logs in
// the run's folder. The feed says how the tests went, not that the Air is free again:
// the result comes before the run has let go of the Air, and a feed can break off while
// its run goes on. For that see inUse.
//
// A case needs the keyboard and may click anywhere, so the board sits at the
// desktop's own level, takes no input and never becomes the active application.
ObjC.import('AppKit');
ObjC.import('CoreGraphics');

// The window suite's app window starts 320 points in.
const WIDTH = 300;
const NAMES = {
    'build-app': 'Build the app', 'build-tests': 'Build the unit tests', 'ctest': 'Unit tests',
    'selftest': 'Self-test', 'scenarios': 'Tests without a window', 'ipc-selftest': 'Plug-in process test',
    'microphone': 'Microphone permission', 'scenarios-gui': 'Window tests', 'real-input': 'Real mouse and keyboard'
};
const PREPARE = ['mac-preflight', 'push-head', 'mac-checkout', 'daf-revision', 'configure-app',
                 'configure-tests', 'donor-check'];
const CLEAN_UP = ['mac-restore', 'footprint'];
const LINGER_SECONDS = 3600;
// NSTextAlignmentRight on Apple silicon; the bridge's constant has the Intel value.
const ALIGN_RIGHT = 2;

const colour = (hex) => $.NSColor.colorWithSRGBRedGreenBlueAlpha(
    ((hex >> 16) & 255) / 255, ((hex >> 8) & 255) / 255, (hex & 255) / 255, 1);
const PLATE = 0x1a1a1c, TEXT = 0xe6e6e6, FAINT = 0x8c8c90, GREEN = 0x60d060, AMBER = 0xe0a030, RED = 0xe05050;

const clock = (seconds) => Math.floor(seconds / 60) + ':' + String(Math.floor(seconds % 60)).padStart(2, '0');
const now = () => Math.floor(Date.now() / 1000);

function read(path) {
    const text = $.NSString.stringWithContentsOfFileEncodingError(path, $.NSISOLatin1StringEncoding, null);
    return text.isNil() ? '' : text.js;
}

function filesIn(folder) {
    const found = $.NSFileManager.defaultManager.contentsOfDirectoryAtPathError(folder, null);
    return found.isNil() ? [] : found.js.map((name) => folder + '/' + name.js);
}

const stepName = (id) => PREPARE.includes(id) ? 'Prepare' : CLEAN_UP.includes(id) ? 'Clean up' : NAMES[id] || id;

function parseFeed(text) {
    const run = { commit: '', plan: [], steps: [], started: 0, progress: '', share: 0, over: '' };
    const step = (id) => {
        const name = stepName(id);
        let found = run.steps.find((s) => s.name === name);
        if (!found) run.steps.push(found = { name: name, seconds: 0, state: 'PASS', from: 0 });
        return found;
    };
    for (const row of text.split('\n')) {
        const cut = row.indexOf(' ');
        if (cut < 0) continue;
        const at = Number(row.slice(0, cut)), line = row.slice(cut + 1);
        run.started = run.started || at;
        let m;
        if ((m = line.match(/^commit (\S+)/))) run.commit = m[1];
        else if ((m = line.match(/^plan (.*)/))) run.plan = m[1].split(' ');
        else if ((m = line.match(/^--- ([a-z-]+) ---$/))) {
            Object.assign(step(m[1]), { state: 'RUN', from: at });
            run.progress = '';
            run.share = 0;
        } else if ((m = line.match(/^\[(PASS|FAIL|SKIP|WARN)\] ([a-z-]+) +(\d+)s/))) {
            const done = step(m[2]);
            done.seconds += Number(m[3]);
            done.state = done.failed || m[1] === 'FAIL' ? 'FAIL' : m[1] === 'SKIP' ? 'SKIP' : 'PASS';
            done.failed = done.state === 'FAIL';
        } else if ((m = line.match(/^\[(\d+)\/(\d+)\]/)) || (m = line.match(/^ *(\d+)\/(\d+) Test /))) {
            run.progress = m[1] + ' of ' + m[2];
            run.share = m[1] / m[2];
        } else if ((m = line.match(/^regress mac: (.*)/))) {
            run.over = m[1];
            // The step this cut short has no row with its seconds.
            for (const s of run.steps) if (s.state === 'RUN') s.seconds += at - s.from;
        }
    }
    return run;
}

// What a suite's app instances have reported so far, from their logs, oldest first: a
// case that failed runs again in a later one. "failed" lists it all the same, "red" goes
// by the latest tries.
function parseCases(folder) {
    const latest = new Map(), failed = new Set(), dealt = new Set();
    let running = [];
    const files = filesIn(folder);
    const number = (log) => Number(log.match(/(\d+)\.log$/)[1]);
    const logs = files.filter((f) => /\/instance\d+\.log$/.test(f)).sort((a, b) => number(a) - number(b));
    const casesIn = (spec) => read(spec).trim().replace(/^gui:/, '').split(',');
    for (const spec of files.filter((f) => /\/instance\d+\.spec$/.test(f)))
        for (const name of casesIn(spec)) dealt.add(name);
    for (const log of logs) {
        const mine = casesIn(log.replace(/log$/, 'spec'));
        let current = '';
        for (const line of read(log).split('\n')) {
            const m = line.match(/^\[(RUN|PASS|FAIL|SKIP)\] ([^\s:]+)/);
            if (!m) continue;
            current = m[1] === 'RUN' ? m[2] : '';
            if (current) continue;
            latest.set(m[2], m[1]);
            if (m[1] === 'FAIL') failed.add(m[2]);
        }
        if (current && files.includes(log.replace(/log$/, 'exit'))) {
            latest.set(current, 'FAIL');
            failed.add(current);
            current = '';
        }
        running = running.filter((earlier) => !earlier.mine.some((name) => mine.includes(name)));
        if (current) running.push({ mine: mine, current: current });
    }
    return { done: latest.size, total: dealt.size, failed: [...failed], red: [...latest.values()].includes('FAIL'), running: running.map((r) => r.current) };
}

// A run leaves its mark on this machine until it has let go of it: a source run the
// claim on its checkout, which goes last of all, a package run its folder. One that
// died, or whose clean-up is left to someone, leaves it too.
function inUse(cache) {
    return filesIn(cache).some((f) => /\/source-claim-\d+$/.test(f) && read(f).trim() !== '')
        || filesIn($.NSHomeDirectory().js + '/dusk-regress-pkg').some((f) => /\/\d{8}-\d{6}$/.test(f));
}

function paragraph(out, text, size, hex, options) {
    const style = $.NSMutableParagraphStyle.alloc.init;
    style.setParagraphSpacing((options || {}).after || 0);
    style.setLineBreakMode(text.includes('\t') ? $.NSLineBreakByClipping : $.NSLineBreakByTruncatingMiddle);
    style.setTabStops($([$.NSTextTab.alloc.initWithTextAlignmentLocationOptions(
        ALIGN_RIGHT, WIDTH - 36, $({}))]));
    const keys = $.NSMutableDictionary.alloc.init;
    keys.setObjectForKey($.NSFont.monospacedDigitSystemFontOfSizeWeight(size, (options || {}).bold ? 0.4 : 0),
                         $.NSFontAttributeName);
    keys.setObjectForKey(colour(hex), $.NSForegroundColorAttributeName);
    keys.setObjectForKey(style, $.NSParagraphStyleAttributeName);
    const from = out.length;
    out.mutableString.appendString(text + '\n');
    out.setAttributesRange(keys, $.NSMakeRange(from, out.length - from));
}

function run(argv) {
    const cache = argv[0], folder = cache + '/' + argv[1], feed = cache + '/board/' + argv[1] + '.feed';
    const app = $.NSApplication.sharedApplication;
    app.setActivationPolicy($.NSApplicationActivationPolicyProhibited);
    const screen = $.NSScreen.screens.objectAtIndex(0).visibleFrame;
    const height = Math.min(screen.size.height - 24, 960);
    const window = $.NSWindow.alloc.initWithContentRectStyleMaskBackingDefer(
        $.NSMakeRect(screen.origin.x + 10, screen.origin.y + screen.size.height - 12 - height, WIDTH, height),
        $.NSWindowStyleMaskBorderless, $.NSBackingStoreBuffered, false);
    window.setLevel($.CGWindowLevelForKey($.kCGDesktopWindowLevelKey) + 1);
    window.setIgnoresMouseEvents(true);
    window.setCollectionBehavior($.NSWindowCollectionBehaviorCanJoinAllSpaces
        | $.NSWindowCollectionBehaviorStationary | $.NSWindowCollectionBehaviorIgnoresCycle);
    window.setBackgroundColor(colour(PLATE));
    const label = (y, h) => {
        const field = $.NSTextField.labelWithString('');
        field.setFrame($.NSMakeRect(14, y, WIDTH - 28, h));
        field.setUsesSingleLineMode(false);
        window.contentView.addSubview(field);
        return field;
    };
    const top = label(height - 156, 142), rest = label(12, height - 200);
    const bar = (hex, width) => {
        const box = $.NSBox.alloc.initWithFrame($.NSMakeRect(16, height - 170, width, 8));
        box.setBoxType($.NSBoxCustom);
        box.setBorderWidth(0);
        box.setFillColor(colour(hex));
        window.contentView.addSubview(box);
        return box;
    };
    bar(0x34343a, WIDTH - 32);
    const filled = bar(GREEN, 0);
    window.orderFrontRegardless;

    for (let changed = now(); ;) {
        const state = parseFeed(read(feed));
        const live = state.steps.find((s) => s.state === 'RUN');
        const suite = live && { 'Tests without a window': 'engine', 'Window tests': 'window' }[live.name];
        const cases = suite ? parseCases(folder + '/' + suite + '-suite') : null;
        let share = state.share, progress = state.progress;
        if (cases && cases.done > 0) {
            progress = cases.done + ' of ' + cases.total;
            share = cases.done / cases.total;
        }
        const failed = state.steps.filter((s) => s.state === 'FAIL');
        const good = state.over === 'OK';
        const busy = !state.over || inUse(cache);
        if (state.over) share = 1;

        const head = $.NSMutableAttributedString.alloc.init;
        paragraph(head, 'Dusk Studio tests', 22, TEXT, { bold: true, after: 2 });
        const ended = state.over ? state.steps.reduce((sum, s) => sum + s.seconds, 0) : now() - state.started;
        const span = { '': 'running for ', lost: 'last heard after ' }[state.over] || 'took ';
        paragraph(head, state.commit.slice(0, 8) + '  -  ' + span + clock(ended), 14, FAINT, { after: 14 });
        const ending = { OK: 'All green', stopped: 'Stopped', lost: 'Lost contact' }[state.over] || 'Failed';
        paragraph(head, state.over ? ending : live ? live.name : 'Starting', 24,
                  state.over ? (good ? GREEN : RED) : AMBER, { bold: true, after: 2 });
        paragraph(head, progress || ' ', 20, TEXT);
        top.setAttributedStringValue(head);
        filled.setFrame($.NSMakeRect(16, height - 170, (WIDTH - 32) * share, 8));
        filled.setFillColor(colour(failed.length || (cases && cases.red) ? RED : GREEN));

        const body = $.NSMutableAttributedString.alloc.init;
        for (const s of state.steps)
            paragraph(body, s.name + '\t' + (s.state === 'RUN' && !state.over ? clock(now() - s.from)
                                             : s.state === 'SKIP' ? 'skipped' : clock(s.seconds)), 17,
                      { RUN: AMBER, PASS: GREEN, FAIL: RED, SKIP: FAINT }[s.state], { after: 5 });
        if (!state.over)
            for (const id of state.plan)
                if (!state.steps.some((s) => s.name === stepName(id)))
                    paragraph(body, stepName(id), 17, FAINT, { after: 5 });
        if (cases && cases.running.length)
            paragraph(body, '\nNow: ' + cases.running.map((name) => name.replace(/^gui\./, '')).join(', '), 13, FAINT, { after: 4 });
        if (cases && cases.failed.length) {
            paragraph(body, '\nDid not pass at first:', 14, RED, { after: 3 });
            for (const name of cases.failed.slice(-8)) paragraph(body, name.replace(/^gui\./, ''), 13, RED);
        }
        paragraph(body, !busy ? '\nThe Air is free to use.'
                              : (state.over ? '\nA run still holds the Air.' : '') + '\nPlease leave mouse and keyboard alone.',
                  14, busy ? TEXT : GREEN);
        rest.setAttributedStringValue(body);

        if (!state.over) changed = now();
        if (now() - changed > LINGER_SECONDS || !$.NSFileManager.defaultManager.fileExistsAtPath(feed)) return;
        $.NSRunLoop.currentRunLoop.runUntilDate($.NSDate.dateWithTimeIntervalSinceNow(1));
    }
}
