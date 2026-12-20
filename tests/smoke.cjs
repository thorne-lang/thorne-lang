"use strict";

const assert = require("node:assert/strict");
const { execFile } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { pathToFileURL } = require("node:url");

const repo = path.resolve(__dirname, "..");
const suffix = process.platform === "win32" ? ".exe" : "";

function run(file, args, { cwd, env, input = "", status = 0 } = {}) {
    return new Promise((resolve, reject) => {
        const child = execFile(file, args, { cwd, env, encoding: "buffer", timeout: 60_000,
            killSignal: "SIGKILL", windowsHide: true }, (error, stdout, stderr) => {
            if ((!error && status === 0) || (error && !error.signal && !error.killed && error.code === status)) {
                resolve(stdout);
            } else {
                reject(new Error(`${path.basename(file)} ${args.join(" ")}: expected exit ${status}\n` +
                    `${error?.message || "Unexpected success"}\n${stderr}\n${stdout}`));
            }
        });
        child.stdin.on("error", (error) => {
            // A normal client can exit before it has consumed all of stdin.
            if (error.code !== "EPIPE" && error.code !== "ECONNRESET") reject(error);
        });
        child.stdin.end(input);
    });
}

async function inTemporaryDirectory(callback) {
    const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "thorne-smoke-")));
    try {
        await callback(dir);
    } finally {
        fs.rmSync(dir, { recursive: true, force: true, maxRetries: 3 });
    }
}

function temporaryEnvironment(dir, base = process.env) {
    return { ...base, TMPDIR: dir, TMP: dir, TEMP: dir };
}

function fixture(dir, name, contents) {
    const file = path.join(dir, name);
    fs.writeFileSync(file, contents, "utf8");
    return file;
}

async function program(ctx, name, source, { input = "", output = "", std = false } = {}) {
    const src = fixture(ctx.dir, name + ".th", source);
    const exe = path.join(ctx.dir, name + suffix);
    await run(ctx.thc, [src, "-o", exe], { ...ctx, cwd: std ? ctx.stdWorkingDir : ctx.dir });
    // Normalize only the Windows C runtime's line endings.
    const stdout = (await run(exe, [], { ...ctx, input })).toString().replace(/\r\n/g, "\n");
    assert.equal(stdout, output, name);
    return src;
}

const compilerPrograms = {
    parentheses: `
        func difference(int x, int y) int { return (x) - y; }
        func main() i32 { if difference(7, 2) != 5 { return 1; } return 0; }
    `,
    generic_inference: `
        func identity<T>(T value) T { return value; }
        func calculate() int { return 7; }
        func main() i32 {
            let count = calculate();
            if identity(count) != 7 { return 1; }
            if !identity(2 < count) { return 2; }
            return 0;
        }
    `,
    narrow_types: `
        struct Reading { int value; }
        func eight() i8 { return 8; }
        func sixteen() i16 { return 16; }
        func widen(i8 value) int { return value; }
        func total(int a, int b) int { return a + b; }
        func main() i32 {
            let i8 n = eight();
            let i16 w = sixteen();
            let Reading reading = Reading { value: n };
            let [int; 3] values = [n, 1, w];
            if total(widen(n), w) != 24 { return 1; }
            if reading.value != 8 { return 2; }
            if values[0] != 8 || values[2] != 16 { return 3; }
            return 0;
        }
    `,
    references: `
        func increment(&int value) { value += 1; }
        func read(const &int value) int { return value; }
        func main() i32 {
            let int value = 5;
            let &int alias = value;
            increment(alias);
            const int expected = 6;
            if read(expected) != value { return 1; }
            return 0;
        }
    `,
    short_circuit: `
        const bool present = true && true;
        func count(&int hits) bool { hits += 1; return true; }
        func exercise(bool active) int {
            let int hits = 0;
            if !active && count(hits) { return 7; }
            if active || count(hits) { }
            if active && (!active || count(hits)) { }
            return hits;
        }
        func main() i32 { if !present || exercise(true) != 1 { return 1; } return 0; }
    `,
    switch_types: `
        func label(i8 value) int {
            switch value {
                case -1 { return 7; }
                case 1 { return 5; }
                default { return 0; }
            }
        }
        func main() i32 { if label((i8)(-1)) != 7 { return 1; } return 0; }
    `,
    array_index: `
        func selected(int index) int {
            let [int; 3] values = [2, 4, 6];
            values[index] = values[index] + 1;
            return values[index];
        }
        func main() i32 { if selected(1) != 5 { return 1; } return 0; }
    `,
    descending_range: `
        func main() i32 {
            let int total = 0;
            for n in 3..0..-1 { total += n; }
            if total != 6 { return 1; }
            return 0;
        }
    `,
};

async function language(ctx) {
    for (const [name, source] of Object.entries(compilerPrograms)) {
        const src = await program(ctx, name, source);
        if (name === "array_index") {
            const ir = path.join(ctx.dir, name + ".ll");
            await run(ctx.thc, [src, "--emit-llvm", "-o", ir], ctx);
            const assembly = fs.readFileSync(ir, "utf8");
            assert.match(assembly, /icmp ult i64/);
            assert.match(assembly, /call void @llvm\.trap/);
        }
    }
}

async function driver(ctx) {
    // Independent compilations in parallel with the same output basename.
    const builds = [2, 7].map(async (value) => {
        const cwd = path.join(ctx.dir, String(value));
        fs.mkdirSync(cwd);
        const src = fixture(cwd, "main.th", `func main() i32 { return ${value}; }\n`);
        const exe = path.join(cwd, "app" + suffix);
        await run(ctx.thc, [src, "-o", exe], { ...ctx, cwd });
        await run(exe, [], { ...ctx, cwd, status: value });
    });
    const results = await Promise.allSettled(builds);
    for (const result of results) if (result.status === "rejected") throw result.reason;

    const leaf = fixture(ctx.dir, "leaf.th", "func marker() int { return 7; }\n");
    fixture(ctx.dir, "branch.th", 'load "leaf.th";\n');
    const main = fixture(ctx.dir, "module.th", 'load "branch.th";\nfunc call() int { return marker(); }\n');
    const ir = path.join(ctx.dir, "module.ll");
    await run(ctx.thc, [main, "--emit-llvm", "-o", ir], ctx);
    const assembly = fs.readFileSync(ir, "utf8");
    assert.match(assembly, /target datalayout =/);
    assert.match(assembly, /target triple =/);
    const opt = ctx.env.THORNE_LLVM_OPT;
    if (opt) await run(opt, ["-passes=verify", "-disable-output", ir], ctx);

    fixture(ctx.dir, "module.th", "func call() int { return marker(); }\n");
    for (const [count, inputs] of [[1, [leaf, main]], [2, [main, leaf]]]) {
        const rejectedOutput = path.join(ctx.dir, `missing-import-${count}.ll`);
        await run(ctx.thc, [...inputs, "--emit-llvm", "-o", rejectedOutput], { ...ctx, status: 1 });
        assert.ok(!fs.existsSync(rejectedOutput), "unrelated inputs do not grant an implicit import");
    }
}

async function standardLibrary(ctx) {
    await program(ctx, "io", `
        load io;
        func main() i32 { let str line = io::input(); io::println(line); return 0; }
    `, { std: true, input: "hello", output: "hello\n" });
    await program(ctx, "files", `
        load fs;
        func main() i32 {
            if !fs::write_text("sample.txt", "hello") { return 1; }
            if fs::size("sample.txt") != 5 { return 2; }
            if fs::read_text("sample.txt") != "hello" { return 3; }
            if !fs::remove_file("sample.txt") { return 4; }
            return 0;
        }
    `, { std: true });
    await program(ctx, "clock", `
        load time;
        func main() i32 {
            let int start = time::now_ms();
            if start < 0 { return 1; }
            time::sleep_ms(50);
            if time::now_ms() <= start { return 2; }
            return 0;
        }
    `, { std: true });
    await program(ctx, "list", `
        load list;
        func main() i32 {
            let List<int> xs;
            xs.reserve(1);
            xs.push(10);
            xs.push(20);
            xs.set(1, 21);
            if xs.get(0) != 10 { return 1; }
            if xs.last() != 21 { return 2; }
            if xs.remove_at(0) != 10 { return 3; }
            if xs.first() != 21 { return 4; }
            if xs.pop() != 21 { return 5; }
            if !xs.is_empty() { return 6; }
            xs.free();
            return 0;
        }
    `, { std: true });
}

function packet(method, params, id) {
    const body = Buffer.from(JSON.stringify({ jsonrpc: "2.0", method, params, id }));
    return Buffer.concat([Buffer.from(`Content-Length: ${body.length}\r\n\r\n`), body]);
}

function* packets(stream) {
    while (stream.length) {
        const endOfHeader = stream.indexOf("\r\n\r\n");
        assert.ok(endOfHeader >= 0, "missing LSP header");
        const match = /^Content-Length: (\d+)$/.exec(stream.subarray(0, endOfHeader).toString());
        assert.ok(match, "unexpected LSP response headers");
        const start = endOfHeader + 4;
        const end = start + Number(match[1]);
        assert.ok(end <= stream.length, "truncated LSP response");
        yield JSON.parse(stream.subarray(start, end).toString());
        stream = stream.subarray(end);
    }
}

async function languageServer(ctx) {
    const folder = path.join(ctx.dir, "documents with spaces");
    fs.mkdirSync(folder);
    fixture(folder, "helper module.th", "func helper() int { return 7; }\n");
    const td = { uri: pathToFileURL(path.join(folder, "my file.th")).href };
    const position = { line: 1, character: 0 };
    const first = 'load "helper module.th";\nfunc pebble() int { return helper(); }\n';
    const bad = 'func f() int { let str s = "雪🌲é"; return missing; }';
    const input = Buffer.concat([
        packet("initialize", { capabilities: {} }, 1),
        packet("initialized", {}),
        packet("textDocument/didOpen", { textDocument: { ...td, languageId: "thorne", version: 1, text: first } }),
        packet("textDocument/completion", { textDocument: td, position }, 2),
        packet("textDocument/didChange", { textDocument: { ...td, version: 2 }, contentChanges: [{ text: bad }] }),
        packet("textDocument/didClose", { textDocument: td }),
        packet("textDocument/completion", { textDocument: td, position: { line: 0, character: 0 } }, 3),
        packet("shutdown", undefined, 4),
        packet("exit"),
    ]);
    const records = [...packets(await run(ctx.thc, ["--lsp"], { ...ctx, input }))];
    const answers = new Map(records.filter((r) => "id" in r).map((r) => [r.id, r.result]));
    const diags = records.filter((r) => r.method === "textDocument/publishDiagnostics")
        .map((r) => r.params.diagnostics);
    assert.equal(answers.get(1).capabilities.positionEncoding, "utf-16");
    const labels = (id) => answers.get(id).map((item) => item.label);
    assert.ok(labels(2).includes("pebble") && labels(2).includes("helper"));
    assert.ok(!labels(3).includes("pebble"), "closed document symbols must be discarded");
    assert.equal(diags.length, 3);
    assert.deepEqual(diags[0], []);
    assert.deepEqual(diags[2], [], "closing a document clears its diagnostics");
    assert.ok(diags[1].some(({ range }) => range.start.line === 0 &&
        range.start.character === bad.indexOf("missing")), "diagnostic should use UTF-16 columns");
    assert.equal(answers.get(4), null);
}

async function compiler(ctx) {
    const version = (await run(ctx.thc, ["--version"], ctx)).toString();
    assert.match(version, /Thorne/i);
    for (const check of [language, driver, standardLibrary, languageServer]) {
        await check(ctx);
        console.log(`PASS ${check.name}`);
    }
}

async function macosPackage(pkg, dir) {
    assert.equal(process.platform, "darwin", "the macOS package gate requires macOS");
    const notices = "THIRD_PARTY_NOTICES";
    const noticeText = fs.readFileSync(path.join(pkg, notices), "utf8");
    assert.ok(noticeText.trim(), "archive must include third-party notices");
    const bin = path.join(pkg, "bin");
    const images = ["thc", ...fs.readdirSync(bin).filter((file) => file.endsWith(".dylib"))];
    const env = temporaryEnvironment(dir, { HOME: dir, PATH: "/usr/bin:/bin", SHELL: "/bin/zsh" });
    const ctx = { cwd: dir, dir, env, stdWorkingDir: dir };
    for (const name of images) {
        const image = fs.realpathSync(path.join(bin, name));
        assert.equal(path.dirname(image), bin, name);
        await run("/usr/bin/lipo", [image, "-verify_arch", "arm64"], ctx);
        await run("/usr/bin/codesign", ["--verify", "--strict", image], ctx);
        const commands = (await run("/usr/bin/otool", ["-arch", "arm64", "-l", image], ctx)).toString();
        const match = /cmd LC_BUILD_VERSION\b(?:(?!Load command).)*?\bminos ([0-9.]+)/s.exec(commands) ||
            /cmd LC_VERSION_MIN_MACOSX\b(?:(?!Load command).)*?\bversion ([0-9.]+)/s.exec(commands);
        assert.ok(match, `missing macOS deployment target: ${image}`);
        const [major, minor = 0, patch = 0] = match[1].split(".").map(Number);
        assert.ok(major < 15 || (major === 15 && minor === 0 && patch === 0), `${image} requires macOS ${match[1]}`);
        const dylibs = (await run("/usr/bin/otool", ["-arch", "arm64", "-L", image], ctx)).toString();
        for (const line of dylibs.trimEnd().split("\n").slice(1)) {
            const dependency = line.trim().split(" (compatibility version")[0];
            if (dependency.startsWith("/usr/lib/") || dependency.startsWith("/System/Library/")) continue;
            const prefix = "@executable_path/";
            assert.ok(dependency.startsWith(prefix), `${image} refers to ${dependency}`);
            const library = fs.realpathSync(path.join(bin, dependency.slice(prefix.length)));
            assert.equal(path.dirname(library), bin, dependency);
        }
    }
    await run("/bin/bash", [path.join(pkg, "install.sh")], ctx);
    const installed = path.join(dir, ".thorne");
    const thc = path.join(installed, "bin", "thc");
    assert.equal(fs.readFileSync(path.join(installed, notices), "utf8"), noticeText);
    // All checks use the installed binary and standard library, not the checkout.
    await compiler({ ...ctx, thc });
    console.log("PASS macosPackage");
}

async function main() {
    const [, , mode, target, flag] = process.argv;
    assert.ok(target && ((mode === "compiler" && (!flag || flag === "--installed")) ||
        (mode === "macos-package" && !flag)),
        "usage: node tests/smoke.cjs (compiler <thc> [--installed] | macos-package <unpacked-folder>)");
    const absolute = fs.realpathSync(target);
    await inTemporaryDirectory((dir) => mode === "compiler"
        ? compiler({ cwd: dir, dir, env: temporaryEnvironment(dir), thc: absolute, stdWorkingDir: flag ? dir : repo })
        : macosPackage(absolute, dir));
}

main().catch((error) => {
    console.error(error);
    process.exitCode = 1;
});
