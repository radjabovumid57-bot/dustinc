// Runs inside VS Code's extension host (see tools/vscode_test.py).
'use strict';
const vscode = require('vscode');
const fs = require('fs');
const path = require('path');

const wait = ms => new Promise(r => setTimeout(r, ms));

async function until(what) {
    for (let i = 0; i < 100; i++) {
        if (what()) return true;
        await wait(100);
    }
    return false;
}

exports.run = async function () {
    const folder = process.env.DUSTINC_TEST_DIR;
    const results = [];
    const check = (name, ok, detail) => results.push((ok ? 'ok   ' : 'FAIL ') + name + (ok ? '' : ' ' + JSON.stringify(detail)));
    try {
        const file = vscode.Uri.file(path.join(folder, 'main.dust'));
        const document = await vscode.workspace.openTextDocument(file);
        const editor = await vscode.window.showTextDocument(document);
        check('language', document.languageId === 'dustinc', document.languageId);
        const problems = () => vscode.languages.getDiagnostics(file);
        const at = (line, character) => new vscode.Position(line, character);
        const run = (command, ...args) => vscode.commands.executeCommand(command, file, ...args);

        await wait(2000);
        check('a good file has no errors', problems().length === 0, problems());

        // Unsaved text with an error; Cyrillic before it moves byte columns.
        await editor.edit(e => e.insert(at(document.lineCount, 0), '    print("привет", nothing)\n'));
        const appeared = await until(() => problems().length === 1);
        check('error while typing', appeared, problems());
        if (appeared) {
            const p = problems()[0];
            check('error message', p.message.includes('nothing'), p.message);
            check('error place', document.getText(p.range) === 'nothing', [document.getText(p.range), p.range]);
        }
        check('nothing was saved', !fs.readFileSync(file.fsPath, 'utf8').includes('nothing'), '');
        await editor.edit(e => e.insert(at(document.lineCount, 0), '    x: int = "no"\n'));
        check('every error is shown', await until(() => problems().length === 2), problems());
        await vscode.commands.executeCommand('undo');
        await vscode.commands.executeCommand('undo');
        check('errors go away', await until(() => problems().length === 0), problems());

        const line = document.getText().split(/\r?\n/).findIndex(l => l.includes('helper.double(21)'));
        const column = document.lineAt(line).text.indexOf('double');
        const members = await run('vscode.executeCompletionItemProvider', at(line, column), '.');
        const labels = members.items.map(i => typeof i.label === 'string' ? i.label : i.label.label);
        check('completion after a module', labels.includes('double'), labels.slice(0, 20));
        const hovers = await run('vscode.executeHoverProvider', at(line, column + 1));
        const shown = hovers.map(h => h.contents.map(c => c.value || c).join(' ')).join(' ');
        check('hover', shown.includes('function double(x: int) -> int') && shown.includes('Twice'), shown);
        const places = await run('vscode.executeDefinitionProvider', at(line, column + 1));
        check('definition', places.length >= 1 && places[0].uri.fsPath.endsWith('helper.dust'), places);
        const outline = await run('vscode.executeDocumentSymbolProvider');
        check('outline', outline.some(s => s.name === 'main'), outline.map(s => s.name));
    } catch (error) {
        results.push('FAIL ' + error.stack);
    }
    fs.writeFileSync(path.join(folder, 'results.txt'), results.join('\n') + '\n');
};
