// What the Air's status board says about a run, from files laid out as a run leaves
// them there. AppKit is a stand-in that keeps the text, so the look of the board still
// has to be seen on the Air.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const vm = require("node:vm");

const home = fs.mkdtempSync(path.join(os.tmpdir(), "dusk-status-board-"));
const cache = path.join(home, ".cache/dusk-regress");
const claim = path.join(cache, "source-claim-1234");
const source = fs.readFileSync(path.join(__dirname, "../scripts/regress/mac/status-board.js"), "utf8");

function write(file, ...lines) {
    fs.mkdirSync(path.dirname(file), {recursive: true});
    fs.writeFileSync(file, lines.map(line => line + "\n").join(""));
}
const feed = (run, ...lines) => write(path.join(cache, "board", run + ".feed"), ...lines);

// The board's first picture of a run at that second: its text and the bar's colour.
function board(run, second) {
    const fields = [];
    let bar;
    const anything = new Proxy(function () {}, {
        get: (target, key) => key === Symbol.toPrimitive ? () => 0 : anything, apply: () => anything});
    const nil = {isNil: () => true}, value = js => ({isNil: () => false, js});
    const known = {
        NSString: {stringWithContentsOfFileEncodingError: file =>
            fs.existsSync(file) ? value(fs.readFileSync(file, "latin1")) : nil},
        NSFileManager: {defaultManager: {
            contentsOfDirectoryAtPathError: folder =>
                fs.existsSync(folder) ? value(fs.readdirSync(folder).map(name => ({js: name}))) : nil,
            fileExistsAtPath: file => fs.existsSync(file)}},
        NSHomeDirectory: () => value(home),
        NSScreen: {screens: {objectAtIndex: () =>
            ({visibleFrame: {origin: {x: 0, y: 0}, size: {width: 1470, height: 900}}})}},
        NSColor: {colorWithSRGBRedGreenBlueAlpha: (...parts) =>
            parts.slice(0, 3).map(part => Math.round(part * 255).toString(16).padStart(2, "0")).join("")},
        NSBox: {alloc: {initWithFrame: () => ({setBoxType() {}, setBorderWidth() {}, setFrame() {},
            setFillColor(colour) { bar = colour; }})}},
        NSTextField: {labelWithString() {
            const field = {setFrame() {}, setUsesSingleLineMode() {},
                setAttributedStringValue(text) { field.text = text.text; }};
            fields.push(field);
            return field;
        }},
        NSMutableAttributedString: {alloc: {get init() {
            const text = {text: "", setAttributesRange() {}, get length() { return text.text.length; },
                mutableString: {appendString(more) { text.text += more; }}};
            return text;
        }}},
        NSRunLoop: {currentRunLoop: {runUntilDate() { throw "drawn"; }}}
    };
    const context = vm.createContext({ObjC: {import() {}}, Date: {now: () => second * 1000},
        $: new Proxy(function () {}, {get: (target, key) => key in known ? known[key] : anything,
            apply: () => anything})});
    vm.runInContext(source, context);
    assert.throws(() => context.run([cache, run]), thrown => thrown === "drawn");
    return {text: fields.map(field => field.text).join(""), bar};
}
function says(run, second, expected, never = []) {
    const {text, bar} = board(run, second);
    for (const line of expected) assert.ok(text.split("\n").includes(line), `no "${line}" in:\n${text}`);
    for (const line of never) assert.ok(!text.includes(line), `"${line}" in:\n${text}`);
    return bar;
}
const FREE = "The Air is free to use.", HELD = "A run still holds the Air.", GREEN = "60d060", RED = "e05050";

try {
    const start = ["1000 commit 0123456789abcdef", "1000 plan push-head build-app ctest mac-restore",
        "1000 [PASS] mac-preflight                   3s", "1000 --- push-head ---",
        "1005 [PASS] push-head                       5s", "1005 --- build-app ---", "1010 [12/48] Building CXX object"];
    const run = "regress-01234567-10";
    write(claim, run);

    feed(run, ...start);
    says(run, 1065, ["01234567  -  running for 1:05", "Build the app", "12 of 48", "Prepare\t0:08", "Build the app\t1:00",
        "Unit tests", "Please leave mouse and keyboard alone."], [FREE, HELD]);

    // The result comes before the run has let go of the Air. A claim cut short is none.
    feed(run, ...start, "1105 [PASS] build-app                     100s", "1105 regress mac: OK");
    says(run, 1106, ["All green", "01234567  -  took 1:48", HELD], [FREE]);
    for (const none of [() => write(claim), () => fs.rmSync(claim)]) {
        none();
        assert.equal(says(run, 1106, ["All green", FREE], [HELD]), GREEN);
    }
    // A package run has no board of its own, only its folder.
    const packageRun = path.join(home, "dusk-regress-pkg/20261224-120000");
    fs.mkdirSync(packageRun, {recursive: true});
    says(run, 1106, ["All green", HELD], [FREE]);
    fs.rmdirSync(packageRun);

    // A run that ended in a step: the step's time counts and stands still.
    write(claim, run);
    for (const [word, title, span] of [["stopped", "Stopped", "took"], ["lost", "Lost contact", "last heard after"]]) {
        feed(run, ...start, "1065 regress mac: " + word);
        says(run, 5000, [title, `01234567  -  ${span} 1:08`, "Build the app\t1:00", HELD], [FREE]);
    }
    feed(run, "1000 commit 0123456789abcdef", "1000 plan push-head", "1000 [FAIL] mac-preflight                   3s  exit 1",
        "1000 regress mac: FAILED");
    fs.rmSync(claim);
    assert.equal(says(run, 1001, ["Failed", "Prepare\t0:03", FREE]), RED);

    // A case that passed on its second try still did not pass at first, and the logs
    // of another run of the same commit are not this one's.
    feed(run, "1000 commit 0123456789abcdef", "1000 plan scenarios-gui", "1000 --- scenarios-gui ---");
    const suite = name => path.join(cache, run, "window-suite", name);
    write(suite("instance1.spec"), "gui:gui.one,gui.two,gui.three");
    write(suite("instance1.log"), "[RUN] gui.one", "[PASS] gui.one (5 ms)", "[RUN] gui.two", "[FAIL] gui.two: no",
          "[RUN] gui.three");
    write(path.join(cache, "regress-01234567-9/window-suite/instance1.log"), "[FAIL] gui.other: no");
    assert.equal(says(run, 1030, ["Window tests", "2 of 3", "Now: three", "Did not pass at first:", "two"], ["other"]), RED);
    write(suite("instance10.log"), "[RUN] gui.two", "[PASS] gui.two (5 ms)");
    write(suite("instance10.spec"), "gui:gui.two");
    write(suite("instance2.log"), "[RUN] gui.two", "[FAIL] gui.two: again");
    assert.equal(says(run, 1040, ["2 of 3", "Did not pass at first:", "two"], ["other"]), GREEN);

    // The suite without a window has a folder of its own and two instances at once.
    feed(run, "1000 commit 0123456789abcdef", "1000 plan scenarios", "1000 --- scenarios ---");
    const engine = name => path.join(cache, run, "engine-suite", name);
    write(engine("instance1.spec"), "engine.one,engine.two");
    write(engine("instance2.spec"), "device.one,device.two");
    write(engine("instance1.log"), "[RUN] engine.one", "[FAIL] engine.one: no", "[RUN] engine.two");
    write(engine("instance2.log"), "[RUN] device.one", "[PASS] device.one (5 ms)");
    assert.equal(says(run, 1010, ["Tests without a window", "2 of 4", "engine.one", "Now: engine.two"], ["device"]), RED);
    write(engine("instance2.log"), "[RUN] device.one", "[PASS] device.one (5 ms)", "[RUN] device.two");
    says(run, 1011, ["Now: engine.two, device.two"]);
    // The first instance died in its case, and a third has the one it never reached.
    write(engine("instance1.spec"), "engine.one,engine.two,engine.three");
    write(engine("instance3.spec"), "engine.three");
    write(engine("instance3.log"), "[RUN] engine.three");
    says(run, 1012, ["Now: device.two, engine.three"]);
    // A crash in the last case leaves no remaining work for a successor.
    write(engine("instance2.exit"), "139");
    assert.equal(says(run, 1013, ["Now: engine.three", "device.two"], ["Now: device.two"]), RED);
} finally {
    fs.rmSync(home, {recursive: true});
}
console.log("status board: progress, results, time of a run cut short, when the Air is free, retried cases and run identity");
