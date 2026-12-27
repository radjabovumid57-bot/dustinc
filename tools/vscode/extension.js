// Errors while typing (from "dustinc check"), completion, hover, go to
// definition and the outline for .dust files.
'use strict';
const vscode = require('vscode');
const { execFile } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');
const lib = require('./analyze');

const DELAY = 400; // milliseconds without typing before a check

// Folders from `start` up to the top of the disk.
function* upwards(start) {
    for (let dir = start; ; dir = path.dirname(dir)) {
        yield dir;
        if (dir === path.dirname(dir)) return;
    }
}

function compiler(document) {
    const set = vscode.workspace.getConfiguration('dustinc', document.uri).get('compiler');
    if (set) return set;
    const name = process.platform === 'win32' ? 'dustinc.exe' : 'dustinc';
    const starts = [path.dirname(document.uri.fsPath),
        ...(vscode.workspace.workspaceFolders || []).map(f => f.uri.fsPath)];
    for (const start of starts)
        for (const dir of upwards(start))
            for (const built of [path.join(dir, 'build', 'Release', name), path.join(dir, 'build', name)])
                if (fs.existsSync(built)) return built;
    return name;
}

// The file of an imported module: next to this one, then std/ and sdk/*/ above.
function moduleFile(document, relative) {
    const here = path.dirname(document.uri.fsPath);
    const places = [here];
    for (const dir of upwards(here)) {
        places.push(dir);
        const sdk = path.join(dir, 'sdk');
        if (fs.existsSync(sdk))
            for (const entry of fs.readdirSync(sdk)) places.push(path.join(sdk, entry));
    }
    return places.map(p => path.join(p, relative)).find(p => fs.existsSync(p));
}

function read(file) {
    const open = vscode.workspace.textDocuments.find(d => d.uri.fsPath === file);
    return open ? open.getText() : fs.readFileSync(file, 'utf8');
}

// What a module offers, by the name it is imported under.
function moduleMembers(document, alias) {
    const found = lib.imports(document.getText()).find(i => i.alias === alias);
    const file = found && moduleFile(document, found.path);
    if (!file) return null;
    return { file, items: lib.declarations(read(file)).filter(d => !d.owner) };
}

const KINDS = {
    function: 'Function', struct: 'Struct', class: 'Class', enum: 'Enum',
    trait: 'Interface', constant: 'Constant', variable: 'Variable'
};

function item(declaration) {
    const kind = declaration.owner ? 'Method' : KINDS[declaration.kind];
    const made = new vscode.CompletionItem(declaration.name, vscode.CompletionItemKind[kind]);
    made.detail = declaration.signature;
    made.documentation = declaration.comment;
    return made;
}

const completion = {
    provideCompletionItems(document, position) {
        const before = document.lineAt(position.line).text.slice(0, position.character);
        const member = /([A-Za-z_]\w*)\.\w*$/.exec(before);
        if (member) {
            const module = moduleMembers(document, member[1]);
            if (module) return module.items.map(item);
            // A value: its type is not known here, so offer the methods in this file.
            return lib.declarations(document.getText()).filter(d => d.owner).map(item);
        }
        const own = lib.declarations(document.getText()).filter(d => !d.owner).map(item);
        const words = [...new Set(lib.KEYWORDS)].map(
            w => new vscode.CompletionItem(w, vscode.CompletionItemKind.Keyword));
        const modules = lib.imports(document.getText()).map(
            i => new vscode.CompletionItem(i.alias, vscode.CompletionItemKind.Module));
        return [...own, ...modules, ...words];
    }
};

// The declaration that the word at `position` names, and the file it is in.
function declarationAt(document, position) {
    const range = document.getWordRangeAtPosition(position, /[A-Za-z_]\w*/);
    if (!range) return null;
    const word = document.getText(range);
    const before = document.lineAt(range.start.line).text.slice(0, range.start.character);
    const member = /([A-Za-z_]\w*)\.$/.exec(before);
    const module = member && moduleMembers(document, member[1]);
    const items = module ? module.items : lib.declarations(document.getText());
    const found = items.find(d => d.name === word && (module || member || !d.owner));
    return found ? { found, file: module ? module.file : document.uri.fsPath } : null;
}

const hover = {
    provideHover(document, position) {
        const at = declarationAt(document, position);
        if (!at) return null;
        const text = new vscode.MarkdownString().appendCodeblock(at.found.signature, 'dustinc');
        if (at.found.comment) text.appendText(at.found.comment);
        return new vscode.Hover(text);
    }
};

const definition = {
    provideDefinition(document, position) {
        const at = declarationAt(document, position);
        return at && new vscode.Location(vscode.Uri.file(at.file),
            new vscode.Position(at.found.line, at.found.column));
    }
};

const symbols = {
    provideDocumentSymbols(document) {
        return lib.declarations(document.getText()).map(d => {
            const range = document.lineAt(d.line).range;
            const kind = d.owner ? 'Method' : KINDS[d.kind];
            return new vscode.DocumentSymbol(d.name, d.owner || '', vscode.SymbolKind[kind], range, range);
        });
    }
};

function activate(context) {
    const problems = vscode.languages.createDiagnosticCollection('dustinc');
    const waiting = new Map(); // file -> timer
    const latest = new Map();  // file -> number of the newest check
    const shown = new Map();   // checked file -> files its errors were put on
    const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'dustinc-'));
    let counter = 0;

    function forget(file) {
        for (const on of shown.get(file) || []) problems.delete(vscode.Uri.file(on));
        shown.delete(file);
    }

    function check(document) {
        if (document.languageId !== 'dustinc' || document.uri.scheme !== 'file') return;
        const file = document.uri.fsPath;
        if (!file.endsWith('.dust')) return;
        const number = ++counter;
        latest.set(file, number);
        const copy = path.join(scratch, number + '.dust');
        fs.writeFileSync(copy, document.getText());
        execFile(compiler(document), ['check', file, '--unsaved', copy],
            { encoding: 'utf8', timeout: 20000 }, (error, stdout, stderr) => {
                fs.rm(copy, { force: true }, () => {});
                if (latest.get(file) !== number) return; // typed on since then
                forget(file);
                if (!error) return;
                if (typeof error.code === 'string') { // the compiler did not start
                    vscode.window.setStatusBarMessage(
                        'dustinc: compiler not found, set "dustinc.compiler"', 10000);
                    return;
                }
                const byFile = new Map(); // file -> {uri, list}
                for (const found of lib.diagnostics(stderr)) {
                    const on = found.file || file;
                    const same = path.resolve(on).toLowerCase() === path.resolve(file).toLowerCase();
                    const target = same ? document.uri : vscode.Uri.file(on);
                    const lines = (same ? document.getText() : read(on)).split(/\r?\n/);
                    const line = Math.min(found.line, lines.length - 1);
                    const start = lib.characterColumn(lines[line], found.column);
                    const word = /^\w+|^./.exec(lines[line].slice(start));
                    const range = new vscode.Range(line, start, line, start + (word ? word[0].length : 1));
                    const problem = new vscode.Diagnostic(range, found.message);
                    problem.source = 'dustinc';
                    if (!byFile.has(target.fsPath)) byFile.set(target.fsPath, { uri: target, list: [] });
                    byFile.get(target.fsPath).list.push(problem);
                }
                for (const { uri, list } of byFile.values()) problems.set(uri, list);
                shown.set(file, [...byFile.keys()]);
            });
    }

    function later(document) {
        clearTimeout(waiting.get(document.uri.fsPath));
        waiting.set(document.uri.fsPath, setTimeout(() => check(document), DELAY));
    }

    const language = { language: 'dustinc', scheme: 'file' };
    context.subscriptions.push(problems,
        vscode.workspace.onDidOpenTextDocument(check),
        vscode.workspace.onDidSaveTextDocument(check),
        vscode.workspace.onDidChangeTextDocument(e => later(e.document)),
        vscode.workspace.onDidCloseTextDocument(d => {
            clearTimeout(waiting.get(d.uri.fsPath));
            latest.delete(d.uri.fsPath);
            forget(d.uri.fsPath);
        }),
        vscode.languages.registerCompletionItemProvider(language, completion, '.'),
        vscode.languages.registerHoverProvider(language, hover),
        vscode.languages.registerDefinitionProvider(language, definition),
        vscode.languages.registerDocumentSymbolProvider(language, symbols),
        { dispose: () => fs.rmSync(scratch, { recursive: true, force: true }) });
    vscode.workspace.textDocuments.forEach(check);
}

module.exports = { activate, deactivate() {} };
