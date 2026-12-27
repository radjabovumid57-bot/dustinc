// What the extension knows about dustinc text without the compiler: imports and
// declarations. No VS Code here, so that it can be tested with node alone.
'use strict';

const KEYWORDS = ['function', 'struct', 'class', 'enum', 'trait', 'import', 'extern', 'constant',
    'if', 'elif', 'else', 'while', 'for', 'in', 'return', 'break', 'continue', 'pass', 'match',
    'case', 'unsafe', 'spawn', 'inout', 'take', 'and', 'or', 'not', 'true', 'false', 'self',
    'int', 'u8', 'u16', 'u32', 'u64', 'i8', 'i16', 'i32', 'i64', 'f32', 'f64', 'bool', 'str',
    'List', 'Task', 'Channel', 'Ptr', 'print', 'len', 'str', 'range'];

// Declarations in one file, each with the comment above it.
function declarations(text) {
    const lines = text.split(/\r?\n/);
    const found = [];
    let owner = null; // the struct, class or trait whose body we are in
    for (let i = 0; i < lines.length; i++) {
        const line = lines[i];
        if (/^\S/.test(line) && !line.startsWith('#')) owner = null;
        let m = /^(\s*)(function|struct|class|enum|trait|constant)\s+([A-Za-z_]\w*)/.exec(line);
        let kind, name, column;
        if (m) {
            kind = m[2];
            name = m[3];
            column = line.indexOf(name, m[1].length + kind.length);
        } else if ((m = /^([A-Za-z_]\w*)\s*(:[^=]*)?=[^=]/.exec(line))) {
            kind = 'variable';
            name = m[1];
            column = 0;
        } else {
            continue;
        }
        const comment = [];
        for (let j = i - 1; j >= 0 && /^\s*#/.test(lines[j]); j--)
            comment.unshift(lines[j].replace(/^\s*#\s?/, ''));
        found.push({
            kind, name, line: i, column, owner: /^\s/.test(line) ? owner : null,
            signature: line.trim().replace(/:$/, ''), comment: comment.join('\n')
        });
        if (kind === 'struct' || kind === 'class' || kind === 'trait') owner = name;
    }
    return found;
}

// "import std.strings" -> {alias: 'strings', path: 'std/strings.dust'}
function imports(text) {
    const found = [];
    for (const line of text.split(/\r?\n/)) {
        const m = /^import\s+([A-Za-z_][\w.]*)/.exec(line);
        if (!m) continue;
        const parts = m[1].split('.');
        found.push({ alias: parts[parts.length - 1], path: parts.join('/') + '.dust' });
    }
    return found;
}

// The compiler counts columns in bytes; editors count characters.
function characterColumn(line, byteColumn) {
    return Buffer.from(line, 'utf8').subarray(0, Math.max(0, byteColumn - 1)).toString('utf8').length;
}

// Every "file:line:col: error: message" in the compiler's output.
function diagnostics(output) {
    const found = [...output.matchAll(/^(.*?):(\d+):(\d+): error: (.*)$/gm)].map(
        m => ({ file: m[1], line: Number(m[2]) - 1, column: Number(m[3]), message: m[4].trim() }));
    if (found.length) return found;
    const other = /^(?:dustinc: )?(?:error: )?(.+)$/m.exec(output.trim());
    return [{ file: null, line: 0, column: 1, message: other ? other[1] : 'the check failed' }];
}

module.exports = { KEYWORDS, declarations, imports, characterColumn, diagnostics };
