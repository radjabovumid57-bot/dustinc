#include "parser.hpp"

#include <set>

namespace dust {
namespace {

const std::set<std::string> kKeywords = {
    "function", "struct", "constant", "if",   "elif",  "else", "while", "for", "in",
    "return",   "break",  "continue", "pass", "and",   "or",   "not",   "true", "false",
    "enum",     "match",  "case",     "extern", "import", "unsafe", "inout", "take", "self",
    "class", "trait"};

constexpr int kMaxDepth = 200;

class Parser {
public:
    explicit Parser(const std::vector<Token>& tokens) : toks_(tokens) {}

    Module run() {
        Module module;
        while (cur().kind != Tok::End) {
            if (is("function")) module.functions.push_back(function(false));
            else if (is("struct") || is("class")) module.structs.push_back(struct_decl());
            else if (is("enum")) module.enums.push_back(enum_decl());
            else if (is("trait")) module.traits.push_back(trait_decl());
            else if (is("extern")) extern_block(module);
            else if (is("import")) module.imports.push_back(import_decl());
            else module.top.push_back(statement());
        }
        return module;
    }

private:
    const std::vector<Token>& toks_;
    std::size_t pos_ = 0;
    int depth_ = 0;
    bool in_method_ = false;
    bool half_angle_ = false;  // one ">" of a ">>" is still unused

    // "<T, U>" after the name of a generic function, struct or enum.
    std::vector<std::string> type_params(Bounds& bounds) {
        std::vector<std::string> list;
        if (!accept("<")) return list;
        do {
            Loc loc = cur().loc;
            list.push_back(name());
            for (std::size_t i = 0; i + 1 < list.size(); ++i)
                if (list[i] == list.back()) fail(loc, "duplicate type parameter '" + list.back() + "'");
            bounds.emplace_back();
            if (accept(":")) {
                do {
                    std::string trait = name();
                    if (accept(".")) trait += "." + name();
                    bounds.back().push_back(trait);
                } while (accept("+"));
            }
        } while (accept(","));
        expect(">");
        return list;
    }

    // Closes a type argument list; ">>" closes two of them.
    void close_angle() {
        if (half_angle_) {
            half_angle_ = false;
        } else if (accept(">>")) {
            half_angle_ = true;
        } else {
            expect(">");
        }
    }

    // Keeps deeply nested input from overflowing the compiler's own stack.
    struct Nest {
        Parser& p;
        explicit Nest(Parser& parser) : p(parser) {
            if (++p.depth_ > kMaxDepth) fail(p.cur().loc, "code is nested too deeply");
        }
        ~Nest() { --p.depth_; }
    };

    const Token& cur() const { return toks_[pos_]; }
    const Token& next() {
        const Token& t = toks_[pos_];
        if (t.kind != Tok::End) ++pos_;
        return t;
    }
    bool is(const char* text) const {
        return (cur().kind == Tok::Name || cur().kind == Tok::Punct) && cur().text == text;
    }
    bool accept(const char* text) {
        if (!is(text)) return false;
        next();
        return true;
    }
    void expect(const char* text) {
        if (!accept(text)) fail(cur().loc, std::string("expected '") + text + "'");
    }
    void end_of_line() {
        if (cur().kind != Tok::Newline) fail(cur().loc, "expected end of line");
        next();
    }
    std::string name() {
        if (cur().kind == Tok::Name && cur().text == "self" && in_method_) return next().text;
        if (cur().kind != Tok::Name || kKeywords.count(cur().text))
            fail(cur().loc, "expected a name");
        return next().text;
    }

    TypeExprPtr type_expr() {
        Nest nest(*this);
        auto t = std::make_unique<TypeExpr>();
        t->loc = cur().loc;
        if (accept("function")) {
            t->function = true;
            expect("(");
            while (!accept(")")) {
                t->args.push_back(type_expr());
                if (!accept(",")) {
                    expect(")");
                    break;
                }
            }
            if (accept("->")) t->result = type_expr();
        } else if (accept("[")) {
            t->elem = type_expr();
            expect(";");
            t->size = expression();
            expect("]");
        } else {
            t->name = name();
            if (accept(".")) t->name += "." + name();
            if (accept("<")) {
                do {
                    if (half_angle_) fail(cur().loc, "expected '>'");
                    t->args.push_back(type_expr());
                } while (!half_angle_ && accept(","));
                close_angle();
            }
        }
        return t;
    }

    Param param() {
        Param p;
        p.loc = cur().loc;
        p.take = accept("take");
        p.inout = accept("inout");
        if (p.inout && is("take")) fail(cur().loc, "a parameter is 'inout' or 'take', not both");
        p.name = name();
        expect(":");
        p.annotation = type_expr();
        return p;
    }

    // "name(params) -> type", after the word "function".
    void signature(Function& f, bool method) {
        f.loc = cur().loc;
        f.name = name();
        Loc generic = cur().loc;
        f.type_params = type_params(f.bounds);
        if (method && !f.type_params.empty())
            fail(generic, "a method cannot have its own type parameters yet");
        expect("(");
        bool first = true;
        while (!accept(")")) {
            bool self_next =
                is("self") || (is("inout") && toks_[pos_ + 1].kind == Tok::Name &&
                               toks_[pos_ + 1].text == "self");
            if (first && method && self_next) {
                Param self;
                self.loc = cur().loc;
                self.inout = accept("inout");
                next();
                self.name = "self";
                f.params.push_back(std::move(self));
                f.is_method = true;
            } else {
                f.params.push_back(param());
            }
            first = false;
            if (!accept(",")) {
                expect(")");
                break;
            }
        }
        if (accept("->")) f.result_annotation = type_expr();
    }

    Function function(bool method) {
        next();  // "function"
        Function f;
        signature(f, method);
        if (method && !f.is_method) {
            Param self;
            self.loc = f.loc;
            self.name = "self";
            self.infer = true;
            f.params.insert(f.params.begin(), std::move(self));
            f.is_method = true;
        }
        in_method_ = method;
        f.body = block();
        in_method_ = false;
        return f;
    }

    void open_block() {
        expect(":");
        end_of_line();
        if (cur().kind != Tok::Indent) fail(cur().loc, "expected an indented block");
        next();
    }

    StructDecl struct_decl() {
        StructDecl s;
        s.loc = next().loc;
        s.name = name();
        s.type_params = type_params(s.bounds);
        open_block();
        while (cur().kind != Tok::Dedent) {
            if (is("function")) {
                s.methods.push_back(function(true));
            } else {
                s.fields.push_back(param());
                if (s.fields.back().inout || s.fields.back().take)
                    fail(s.fields.back().loc, "a field cannot be 'inout' or 'take'");
                end_of_line();
            }
        }
        next();
        return s;
    }

    TraitDecl trait_decl() {
        TraitDecl t;
        t.loc = next().loc;
        t.name = name();
        open_block();
        while (cur().kind != Tok::Dedent) {
            expect("function");
            Function f;
            signature(f, true);
            if (!f.type_params.empty()) fail(f.loc, "a trait method cannot be generic");
            if (f.is_method) f.params.erase(f.params.begin());  // self
            end_of_line();
            t.methods.push_back(std::move(f));
        }
        next();
        return t;
    }

    EnumDecl enum_decl() {
        EnumDecl e;
        e.loc = next().loc;
        e.name = name();
        e.type_params = type_params(e.bounds);
        open_block();
        while (cur().kind != Tok::Dedent) {
            Variant v;
            v.loc = cur().loc;
            v.name = name();
            if (accept("(")) {
                while (!accept(")")) {
                    v.fields.push_back(param());
                    if (v.fields.back().inout || v.fields.back().take)
                        fail(v.fields.back().loc, "a field cannot be 'inout' or 'take'");
                    if (!accept(",")) {
                        expect(")");
                        break;
                    }
                }
            }
            end_of_line();
            e.variants.push_back(std::move(v));
        }
        next();
        return e;
    }

    void extern_block(Module& module) {
        next();  // "extern"
        if (cur().kind != Tok::String) fail(cur().loc, "expected \"C\" or a header name");
        Loc loc = cur().loc;
        std::string header = next().text;
        if (header == "C") {
            header.clear();
        } else {
            for (char c : header)
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '/' || c == '-'))
                    fail(loc, "unsupported character in header name");
            if (header.size() < 3 || header.compare(header.size() - 2, 2, ".h") != 0)
                fail(loc, "expected \"C\" or a header name ending in .h");
        }
        open_block();
        while (cur().kind != Tok::Dedent) {
            expect("function");
            ExternFunction e;
            e.header = header;
            signature(e.function, false);
            if (!e.function.type_params.empty())
                fail(e.function.loc, "a C function cannot be generic");
            end_of_line();
            module.externs.push_back(std::move(e));
        }
        next();
    }

    Import import_decl() {
        Import i;
        i.loc = next().loc;
        do {
            i.path.push_back(name());
        } while (accept("."));
        end_of_line();
        return i;
    }

    Block block() {
        Nest nest(*this);
        expect(":");
        end_of_line();
        if (cur().kind != Tok::Indent) fail(cur().loc, "expected an indented block");
        next();
        Block body;
        while (cur().kind != Tok::Dedent) body.push_back(statement());
        next();
        return body;
    }

    StmtPtr make(StmtKind kind) {
        auto s = std::make_unique<Stmt>();
        s->kind = kind;
        s->loc = cur().loc;
        return s;
    }

    StmtPtr if_statement() {
        Nest nest(*this);
        StmtPtr s = make(StmtKind::If);
        next();  // "if" or "elif"
        s->value = expression();
        s->body = block();
        if (is("elif")) {
            s->orelse.push_back(if_statement());
        } else if (accept("else")) {
            s->orelse = block();
        }
        return s;
    }

    Arm arm() {
        Arm a;
        a.loc = cur().loc;
        expect("case");
        if (is("-") || cur().kind == Tok::Int) {
            a.negative = accept("-");
            if (cur().kind != Tok::Int) fail(cur().loc, "expected an integer");
            a.value = next().value;
        } else if (is("_")) {
            next();
            a.wildcard = true;
        } else {
            a.variant = name();
            if (accept(".")) {
                a.qualifier = a.variant;
                a.variant = name();
            }
            if (accept("(")) {
                while (!accept(")")) {
                    a.bindings.push_back(name());
                    if (!accept(",")) {
                        expect(")");
                        break;
                    }
                }
            }
        }
        a.body = block();
        return a;
    }

    StmtPtr match_statement() {
        Nest nest(*this);
        StmtPtr s = make(StmtKind::Match);
        next();  // "match"
        s->value = expression();
        open_block();
        while (cur().kind != Tok::Dedent) s->arms.push_back(arm());
        next();
        return s;
    }

    StmtPtr statement() {
        if (cur().kind == Tok::Indent) fail(cur().loc, "unexpected indentation");
        if (is("function") || is("struct") || is("class") || is("enum") || is("trait") ||
            is("extern") || is("import"))
            fail(cur().loc, "'" + cur().text + "' is only allowed at top level");
        if (is("match")) return match_statement();
        if (is("unsafe")) {
            StmtPtr u = make(StmtKind::Unsafe);
            next();
            u->body = block();
            return u;
        }
        if (is("if")) return if_statement();
        if (is("while")) {
            StmtPtr s = make(StmtKind::While);
            next();
            s->value = expression();
            s->body = block();
            return s;
        }
        if (is("for")) {
            StmtPtr s = make(StmtKind::For);
            next();
            s->name = name();
            expect("in");
            s->value = expression();
            if (accept("..")) s->end = expression();  // else: every element of a list
            s->body = block();
            return s;
        }
        StmtPtr s;
        if (is("return")) {
            s = make(StmtKind::Return);
            next();
            if (cur().kind != Tok::Newline) s->value = expression();
        } else if (is("break") || is("continue") || is("pass")) {
            s = make(is("break") ? StmtKind::Break
                                 : is("continue") ? StmtKind::Continue : StmtKind::Pass);
            next();
        } else if (is("constant")) {
            s = make(StmtKind::Constant);
            next();
            s->name = name();
            if (accept(":")) s->annotation = type_expr();
            expect("=");
            s->value = expression();
        } else {
            s = make(StmtKind::Expr);
            ExprPtr first = expression();
            static const char* ops[] = {"=",  "+=", "-=", "*=",  "/=", "%=",
                                        "&=", "|=", "^=", "<<=", ">>="};
            if (accept(":")) {
                s->kind = StmtKind::Assign;
                s->annotation = type_expr();
                expect("=");
                s->op = "=";
                s->target = std::move(first);
                s->value = expression();
            } else {
                for (const char* op : ops) {
                    if (accept(op)) {
                        s->kind = StmtKind::Assign;
                        s->op = op;
                        s->target = std::move(first);
                        s->value = expression();
                        break;
                    }
                }
                if (s->kind == StmtKind::Expr) s->value = std::move(first);
            }
        }
        end_of_line();
        return s;
    }

    // Binary operator precedence; higher binds tighter. 0 = not a binary operator.
    int precedence() const {
        if (cur().kind != Tok::Name && cur().kind != Tok::Punct) return 0;
        const std::string& t = cur().text;
        if (t == "or") return 1;
        if (t == "and") return 2;
        if (t == "==" || t == "!=" || t == "<" || t == ">" || t == "<=" || t == ">=") return 4;
        if (t == "|") return 5;
        if (t == "^") return 6;
        if (t == "&") return 7;
        if (t == "<<" || t == ">>") return 8;
        if (t == "+" || t == "-") return 9;
        if (t == "*" || t == "/" || t == "%") return 10;
        return 0;
    }

    static ExprPtr make_expr(ExprKind kind, Loc loc, std::string text = "") {
        auto e = std::make_unique<Expr>();
        e->kind = kind;
        e->loc = loc;
        e->text = std::move(text);
        return e;
    }

    ExprPtr expression(int min_prec = 1) {
        Nest nest(*this);
        ExprPtr left = unary(min_prec);
        int links = 0;
        for (;;) {
            int prec = precedence();
            if (prec == 0 || prec < min_prec) return left;
            if (++links > kMaxDepth) fail(cur().loc, "expression is too long, split it up");
            const Token& op = next();
            ExprPtr e = make_expr(ExprKind::Binary, op.loc, op.text);
            e->args.push_back(std::move(left));
            e->args.push_back(expression(prec + 1));
            left = std::move(e);
            if (prec == 4 && precedence() == 4)
                fail(cur().loc, "comparisons cannot be chained, use 'and'");
        }
    }

    ExprPtr unary(int min_prec) {
        Nest nest(*this);
        if (is("not")) {
            if (min_prec > 3) fail(cur().loc, "put 'not' expression in parentheses");
            ExprPtr e = make_expr(ExprKind::Unary, next().loc, "not");
            e->args.push_back(expression(3));
            return e;
        }
        if (is("-") || is("~")) {
            const Token& op = next();
            ExprPtr e = make_expr(ExprKind::Unary, op.loc, op.text);
            e->args.push_back(unary(11));
            return e;
        }
        // "spawn" is a word only in front of a call, so it stays usable as a name.
        if (cur().text == "spawn" && toks_[pos_ + 1].kind == cur().kind &&
            toks_[pos_ + 1].loc.line == cur().loc.line) {
            const Loc loc = next().loc;
            ExprPtr call = postfix();
            if (call->kind != ExprKind::Call) fail(loc, "spawn needs a function call");
            call->spawn = true;
            return call;
        }
        return postfix();
    }

    ExprPtr postfix() {
        ExprPtr e = primary();
        int links = 0;
        for (;;) {
            if (is("[") || is(".")) {
                if (++links > kMaxDepth) fail(cur().loc, "expression is too long, split it up");
            }
            if (is("[")) {
                ExprPtr index = make_expr(ExprKind::Index, next().loc);
                index->args.push_back(std::move(e));
                index->args.push_back(expression());
                expect("]");
                e = std::move(index);
            } else if (is(".")) {
                Loc loc = next().loc;
                std::string member = name();
                if (accept("(")) {
                    ExprPtr call = make_expr(ExprKind::Call, loc, member);
                    call->receiver = std::move(e);
                    arguments(*call);
                    e = std::move(call);
                } else {
                    ExprPtr field = make_expr(ExprKind::Field, loc, member);
                    field->args.push_back(std::move(e));
                    e = std::move(field);
                }
            } else {
                return e;
            }
        }
    }

    // Call arguments, after "(".
    void arguments(Expr& call) {
        while (!accept(")")) {
            std::string label;
            if (cur().kind == Tok::Name && toks_[pos_ + 1].kind == Tok::Punct &&
                toks_[pos_ + 1].text == "=") {
                label = name();
                next();
            }
            call.arg_names.push_back(label);
            call.arg_take.push_back(accept("take"));
            call.arg_inout.push_back(accept("inout"));
            call.args.push_back(expression());
            if (!accept(",")) {
                expect(")");
                break;
            }
        }
    }

    // "function(x: int) -> int: x + 1": a function without a name.
    ExprPtr lambda() {
        const Loc loc = next().loc;
        ExprPtr e = make_expr(ExprKind::Lambda, loc);
        e->lambda = std::make_shared<Function>();
        Function& f = *e->lambda;
        f.loc = loc;
        expect("(");
        while (!accept(")")) {
            f.params.push_back(param());
            if (!accept(",")) {
                expect(")");
                break;
            }
        }
        if (accept("->")) f.result_annotation = type_expr();
        expect(":");
        auto body = std::make_unique<Stmt>();
        body->kind = f.result_annotation ? StmtKind::Return : StmtKind::Expr;
        body->loc = cur().loc;
        body->value = expression();
        f.body.push_back(std::move(body));
        return e;
    }

    ExprPtr primary() {
        const Token& t = cur();
        if (t.kind == Tok::Int) {
            ExprPtr e = make_expr(ExprKind::Int, t.loc);
            e->value = next().value;
            return e;
        }
        if (is("function")) return lambda();
        if (t.kind == Tok::Float) return make_expr(ExprKind::Float, t.loc, next().text);
        if (t.kind == Tok::String) return make_expr(ExprKind::String, t.loc, next().text);
        if (is("true") || is("false")) {
            ExprPtr e = make_expr(ExprKind::Bool, t.loc);
            e->value = next().text == "true";
            return e;
        }
        if (accept("(")) {
            ExprPtr e = expression();
            expect(")");
            return e;
        }
        if (is("[")) {
            ExprPtr e = make_expr(ExprKind::Array, next().loc);
            while (!accept("]")) {
                e->args.push_back(expression());
                if (e->args.size() == 1 && accept(";")) {
                    e->kind = ExprKind::Repeat;
                    e->args.push_back(expression());
                    expect("]");
                    break;
                }
                if (!accept(",")) {
                    expect("]");
                    break;
                }
            }
            return e;
        }
        Loc loc = t.loc;
        std::string id = name();
        if (!accept("(")) return make_expr(ExprKind::Name, loc, id);
        ExprPtr call = make_expr(ExprKind::Call, loc, id);
        arguments(*call);
        return call;
    }
};

}  // namespace

Module parse(const std::vector<Token>& tokens) { return Parser(tokens).run(); }

}  // namespace dust
