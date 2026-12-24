// The Air's status board: what a run is doing, on the desktop behind every window.
//   osascript -l JavaScript status-board.js <feed file>
// The feed holds the run's output, each line behind the epoch second it came at,
// plus a "commit <sha>" and a "plan <step>..." line. The window suite's progress
// comes from the logs the run writes on this machine.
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
    'scenarios-gui': 'Window tests', 'real-input': 'Real mouse and keyboard'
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
        } else if ((m = line.match(/^regress mac: (.*)/))) run.over = m[1];
    }
    return run;
}

// What the running app instance has reported so far, from its logs.
function parseCases(folder) {
    const seen = { done: 0, total: 0, failed: [], current: '' };
    const suite = filesIn(folder + '/window-suite');
    const logs = suite.length > 0 ? suite.filter((f) => /\/instance\d+\.log$/.test(f))
                                  : filesIn($.NSTemporaryDirectory().js).filter((f) => f.includes('duskstudio-scenarios-log'));
    for (const spec of suite.filter((f) => /\/instance1\.spec$/.test(f)))
        seen.total += read(spec).split(',').length;
    for (const log of logs)
        for (const line of read(log).split('\n')) {
            const m = line.match(/^\[(RUN|PASS|FAIL|SKIP)\] ([^\s:]+)/);
            if (!m) continue;
            if (m[1] === 'RUN') { seen.current = m[2]; continue; }
            ++seen.done;
            if (m[1] === 'FAIL') seen.failed.push(m[2]);
            else seen.failed = seen.failed.filter((name) => name !== m[2]);
        }
    return seen;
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
    const feed = argv[0], cache = feed.replace(/\/[^/]*\/[^/]*$/, '');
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
        const token = filesIn(cache).find((f) => f.includes('/regress-' + state.commit));
        const live = state.steps.find((s) => s.state === 'RUN');
        const cases = live && token && /window$|^Window/.test(live.name) ? parseCases(token + '/t') : null;
        let share = state.share, progress = state.progress;
        if (cases && cases.done > 0) {
            progress = cases.total > 0 ? Math.min(cases.done, cases.total) + ' of ' + cases.total : cases.done + ' done';
            share = cases.total > 0 ? Math.min(1, cases.done / cases.total) : 0;
        }
        const failed = state.steps.filter((s) => s.state === 'FAIL');
        const good = state.over === 'OK';
        if (state.over) share = 1;

        const head = $.NSMutableAttributedString.alloc.init;
        paragraph(head, 'Dusk Studio tests', 22, TEXT, { bold: true, after: 2 });
        const ended = state.over ? state.steps.reduce((sum, s) => sum + s.seconds, 0) : now() - state.started;
        paragraph(head, state.commit.slice(0, 8) + (state.over ? '  -  took ' : '  -  running for ') + clock(ended),
                  14, FAINT, { after: 14 });
        paragraph(head, state.over ? (good ? 'All green' : state.over === 'stopped' ? 'Stopped' : 'Failed') : live ? live.name : 'Starting', 24,
                  state.over ? (good ? GREEN : RED) : AMBER, { bold: true, after: 2 });
        paragraph(head, progress || ' ', 20, TEXT);
        top.setAttributedStringValue(head);
        filled.setFrame($.NSMakeRect(16, height - 170, (WIDTH - 32) * share, 8));
        filled.setFillColor(colour(failed.length || (cases && cases.failed.length) ? RED : GREEN));

        const body = $.NSMutableAttributedString.alloc.init;
        for (const s of state.steps)
            paragraph(body, s.name + '\t' + (s.state === 'RUN' ? clock(now() - s.from)
                                             : s.state === 'SKIP' ? 'skipped' : clock(s.seconds)), 17,
                      { RUN: AMBER, PASS: GREEN, FAIL: RED, SKIP: FAINT }[s.state], { after: 5 });
        if (!state.over)
            for (const id of state.plan)
                if (!state.steps.some((s) => s.name === stepName(id)))
                    paragraph(body, stepName(id), 17, FAINT, { after: 5 });
        if (cases && cases.current)
            paragraph(body, '\nNow: ' + cases.current.replace(/^gui\./, ''), 13, FAINT, { after: 4 });
        if (cases && cases.failed.length) {
            paragraph(body, '\nDid not pass at first:', 14, RED, { after: 3 });
            for (const name of cases.failed.slice(-8)) paragraph(body, name.replace(/^gui\./, ''), 13, RED);
        }
        paragraph(body, state.over ? '\nThe Air is free to use.'
                                   : '\nPlease leave mouse and keyboard alone.', 14, state.over ? GREEN : TEXT);
        rest.setAttributedStringValue(body);

        if (!state.over) changed = now();
        if (now() - changed > LINGER_SECONDS || !$.NSFileManager.defaultManager.fileExistsAtPath(feed)) return;
        $.NSRunLoop.currentRunLoop.runUntilDate($.NSDate.dateWithTimeIntervalSinceNow(1));
    }
}
