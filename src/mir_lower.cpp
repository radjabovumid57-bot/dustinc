#include <map>
#include <set>
#include <utility>

#include "mir_passes.hpp"

namespace dust::mir {
namespace {

bool is_constant(const Expr& e) {
    if (e.kind == ExprKind::Int || e.kind == ExprKind::Float || e.kind == ExprKind::String ||
        e.kind == ExprKind::Bool)
        return true;
    return e.kind == ExprKind::Unary && e.text == "-" &&
           (e.args[0]->kind == ExprKind::Int || e.args[0]->kind == ExprKind::Float);
}

Operand constant(const Expr& e) {
    Operand o;
    o.type = e.type;
    o.negative = e.kind == ExprKind::Unary;
    const Expr& v = o.negative ? *e.args[0] : e;
    o.number = v.value;
    o.text = v.text;
    return o;
}

Operand number(const Type* type, std::uint64_t value) {
    Operand o;
    o.type = type;
    o.number = value;
    return o;
}

Operand copy_of(const Place& place) {
    Operand o;
    o.kind = Operand::Copy;
    o.place = place;
    o.type = place.type();
    return o;
}

Rvalue rvalue(Rvalue::Kind kind, std::vector<Operand> args, std::string op = "") {
    Rvalue r;
    r.kind = kind;
    r.args = std::move(args);
    r.op = std::move(op);
    return r;
}

// Lowers one function. Every value that is read goes through its own temporary,
// which fixes the order of evaluation as left to right.
using Takes = std::map<std::string, std::set<std::size_t>>;  // symbol -> "take" arguments

class Builder {
public:
    Builder(const Type* bool_type, const Type* int_type, Takes& takes)
        : bool_(bool_type), int_(int_type), take_(takes) {}

    Function run(const dust::Function& f) {
        out_.name = f.cname;
        out_.source = f.name;
        out_.result = f.result;
        scopes_.assign(1, {});
        owned_.assign(1, {});
        for (const Param& p : f.params) {
            Place place = local(p.type, p.name, p.inout);
            place.deref = p.inout;
            scopes_[0][p.inout ? "(*v_" + p.name + ")" : "v_" + p.name] = place;
            if (p.type->owns && !p.inout) {
                if (p.take) owned_[0].push_back(place);
                else out_.locals.back().borrowed = true;
            }
        }
        out_.params = static_cast<int>(f.params.size());
        start(new_block());
        block(f.body);
        // The checker proved that a function with a result cannot get here.
        if (f.result->kind == TypeKind::Void) {
            drop_from(0, 0);
            terminate(Terminator::Return);
        } else {
            terminate(Terminator::Unreachable);
        }
        finish();
        return std::move(out_);
    }

    // The top-level statements of the main file, or a call of main().
    Function entry(const Module& root) {
        out_.name = "dust_entry";
        out_.source = "<top level>";
        scopes_.assign(1, {});
        owned_.assign(1, {});
        start(new_block());
        bool has_statements = false;
        for (const auto& s : root.top) {
            if (s->is_static) continue;
            has_statements = true;
            statement(*s);
        }
        if (!has_statements)
            for (const auto& f : root.functions)
                if (f.name == "main") {
                    Instruction call;
                    call.kind = Instruction::Call;
                    call.callee = f.cname;
                    emit(std::move(call));
                }
        drop_from(0, 0);
        for (const auto& s : root.top)
            if (s->is_static && s->kind == StmtKind::Assign && s->type->owns) {
                Place global;
                global.global = s->cname;
                global.base = s->type;
                drop(global);
            }
        terminate(Terminator::Return);
        finish();
        return std::move(out_);
    }

private:
    const Type* bool_;
    const Type* int_;
    Takes& take_;
    Function out_;
    int current_ = 0;
    std::vector<std::map<std::string, Place>> scopes_;
    struct Loop {
        int again, done;            // blocks for continue and break
        std::size_t scopes, temps;  // what was alive when the loop began
    };
    std::vector<Loop> loops_;
    std::vector<std::vector<Place>> owned_;  // per scope: variables to free
    std::vector<Place> temps_;               // values made by the current statement
    Loc loc_;

    // ---- graph ----

    int new_block() {
        out_.blocks.emplace_back();
        return static_cast<int>(out_.blocks.size()) - 1;
    }
    void start(int block) { current_ = block; }
    Block& here() { return out_.blocks[static_cast<std::size_t>(current_)]; }
    void emit(Instruction i) {
        i.loc = i.kind == Instruction::Check ? i.loc : loc_;
        here().code.push_back(std::move(i));
    }

    // ---- ownership ----

    void drop(const Place& place) {
        Instruction i;
        i.kind = Instruction::Drop;
        i.dest = place;
        emit(std::move(i));
    }

    // Frees temporaries above `temps` and the variables of scopes from `scope` on.
    // Dropping something already moved away does nothing.
    void drop_from(std::size_t scope, std::size_t temps) {
        for (std::size_t i = temps_.size(); i > temps; --i) drop(temps_[i - 1]);
        for (std::size_t s = owned_.size(); s > scope; --s)
            for (std::size_t i = owned_[s - 1].size(); i > 0; --i) drop(owned_[s - 1][i - 1]);
    }

    void release(std::size_t mark) {
        for (std::size_t i = temps_.size(); i > mark; --i) drop(temps_[i - 1]);
        temps_.resize(mark);
    }

    // A new value that nobody else owns yet.
    Operand fresh(const Type* type, Rvalue value) {
        Operand o = temp(type, std::move(value));
        if (type->owns) {
            out_.locals.back().borrowed = false;
            temps_.push_back(o.place);
        }
        return o;
    }

    // The value of e for someone who will keep it.
    Operand consume(const Expr& e) {
        if (!e.type->owns || e.function_ref) return value(e);  // a named function is a constant
        loc_ = e.loc;
        const bool named = e.kind == ExprKind::Name || e.kind == ExprKind::Index ||
                           (e.kind == ExprKind::Field && !e.variant);
        Operand o;
        if (named) {
            Place p = place(e);
            if (e.type->copies) return moved_temp(e.type, rvalue(Rvalue::Clone, {copy_of(p)}));
            if (!p.path.empty())
                fail(e.loc, "cannot move out of a field or element, use .clone()");
            const Local& source = out_.locals[static_cast<std::size_t>(p.local)];
            if (source.element && source.borrowed)
                fail(e.loc, "cannot move '" + source.name + "': it stays in the list, " +
                                "use .clone() or take elements out with pop()");
            if (source.borrowed)
                fail(e.loc, "cannot move '" + source.name + "': it is only borrowed, use .clone()" +
                                (source.name == "self" ? "" : " or declare the parameter 'take'"));
            if (p.deref)
                fail(e.loc, "cannot move out of an 'inout' parameter, use .clone()");
            o = copy_of(p);
            o.kind = Operand::Move;
            Operand moved = fresh(e.type, rvalue(Rvalue::Use, {o}));
            moved.kind = Operand::Move;
            return moved;
        }
        o = value(e);
        if (o.kind != Operand::Const) o.kind = Operand::Move;  // a literal owns nothing
        return o;
    }

    Operand moved_temp(const Type* type, Rvalue value) {
        Operand o = fresh(type, std::move(value));
        o.kind = Operand::Move;
        return o;
    }

    void terminate(Terminator::Kind kind, int then = -1) {
        here().end.kind = kind;
        here().end.then = then;
    }
    void jump(int target) { terminate(Terminator::Goto, target); }
    void branch(const Operand& condition, int then, int otherwise) {
        terminate(Terminator::Branch, then);
        here().end.value = condition;
        here().end.has_value = true;
        here().end.otherwise = otherwise;
    }
    // Code after return, break or continue goes to a block nothing jumps to.
    void dead() { start(new_block()); }

    // Removes the blocks that cannot be reached and renumbers the rest.
    void finish() {
        std::vector<int> index(out_.blocks.size(), -1);
        std::vector<int> work{0};
        index[0] = 0;
        while (!work.empty()) {
            const Terminator& end = out_.blocks[static_cast<std::size_t>(work.back())].end;
            work.pop_back();
            for (int next : {end.then, end.otherwise})
                if (next >= 0 && index[static_cast<std::size_t>(next)] < 0) {
                    index[static_cast<std::size_t>(next)] = 0;
                    work.push_back(next);
                }
        }
        std::vector<Block> kept;
        for (std::size_t i = 0; i < out_.blocks.size(); ++i)
            if (index[i] >= 0) {
                index[i] = static_cast<int>(kept.size());
                kept.push_back(std::move(out_.blocks[i]));
            }
        for (Block& b : kept) {
            if (b.end.then >= 0) b.end.then = index[static_cast<std::size_t>(b.end.then)];
            if (b.end.otherwise >= 0)
                b.end.otherwise = index[static_cast<std::size_t>(b.end.otherwise)];
        }
        out_.blocks = std::move(kept);
    }

    // ---- locals ----

    Place local(const Type* type, const std::string& name = "", bool by_reference = false) {
        out_.locals.push_back({type, name, by_reference});
        Place p;
        p.local = static_cast<int>(out_.locals.size()) - 1;
        p.base = type;
        return p;
    }

    void assign(const Place& dest, Rvalue value) {
        Instruction i;
        i.dest = dest;
        i.value = std::move(value);
        emit(std::move(i));
    }

    Operand temp(const Type* type, Rvalue value) {
        Place place = local(type);
        out_.locals.back().borrowed = type->owns;  // fresh() clears this
        assign(place, std::move(value));
        return copy_of(place);
    }

    void check(Instruction::CheckKind kind, Operand value, Loc loc, std::uint64_t limit = 0,
               const Type* target = nullptr) {
        Instruction i;
        i.kind = Instruction::Check;
        i.check = kind;
        i.args.push_back(std::move(value));
        i.limit = limit;
        i.target = target;
        i.loc = loc;
        emit(std::move(i));
    }

    Place lookup(const std::string& cname, const Type* type) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto found = it->find(cname);
            if (found != it->end()) return found->second;
        }
        Place global;
        global.global = cname;
        global.base = type;
        return global;
    }

    // ---- expressions ----

    // The variable, or part of one, that an expression names.
    Place place(const Expr& e) {
        if (e.kind == ExprKind::Name) return lookup(e.cname, e.type);
        if (e.kind == ExprKind::Field && !e.variant) {
            Place p = place(*e.args[0]);
            p.path.push_back({Projection::Field, e.text, -1, 0, e.type, false, {}});
            return p;
        }
        if (e.kind == ExprKind::Index) {
            Place p = place(*e.args[0]);
            const std::uint64_t length = e.args[0]->type->length;
            const bool list = e.args[0]->type->kind == TypeKind::List;
            Operand index = value(*e.args[1]);
            // A constant index is stored in a local too, so a place only names locals.
            if (index.kind == Operand::Const) index = temp(index.type, rvalue(Rvalue::Use, {index}));
            if (!list) check(Instruction::Bounds, index, e.loc, length);
            p.path.push_back({Projection::Index, "", index.place.local, 0, e.type, list, e.loc});
            return p;
        }
        Operand o = value(e);
        if (o.kind == Operand::Const) o = temp(o.type, rvalue(Rvalue::Use, {o}));
        return o.place;
    }

    std::vector<Operand> values(const Expr& e) {
        std::vector<Operand> list;
        for (const auto& a : e.args) list.push_back(consume(*a));
        return list;
    }

    // Emits the code that computes e and returns the operand holding it.
    Operand value(const Expr& e) {
        if (e.function_ref) {
            Operand o;
            o.type = e.type;
            o.text = e.cname;
            return o;
        }
        if (is_constant(e)) return constant(e);
        loc_ = e.loc;
        switch (e.kind) {
            case ExprKind::Lambda: {
                std::vector<Operand> kept = values(e);
                loc_ = e.loc;
                return fresh(e.type, rvalue(Rvalue::Closure, std::move(kept), e.cname));
            }
            case ExprKind::Field:
                if (e.variant) return variant(e, {});
                [[fallthrough]];
            case ExprKind::Name:
            case ExprKind::Index: {
                Place source = place(e);
                // A global can change under a borrow, so take a copy of it.
                if (source.local < 0 && e.type->owns)
                    return fresh(e.type, rvalue(Rvalue::Clone, {copy_of(source)}));
                return temp(e.type, rvalue(Rvalue::Use, {copy_of(source)}));
            }
            case ExprKind::Unary: {
                Operand a = value(*e.args[0]);
                return temp(e.type, rvalue(Rvalue::Unary, {a}, e.text));
            }
            case ExprKind::Binary:
                return binary(e);
            case ExprKind::Call:
                return call(e);
            case ExprKind::Array:
                return fresh(e.type, rvalue(e.type->kind == TypeKind::List ? Rvalue::List
                                                                          : Rvalue::Array,
                                            values(e)));
            case ExprKind::Repeat:
                return fresh(e.type, rvalue(Rvalue::Repeat, {value(*e.args[0])}));
            default:
                return constant(e);
        }
    }

    Operand binary(const Expr& e) {
        const std::string& op = e.text;
        if (op == "and" || op == "or") {
            Place result = local(e.type);
            assign(result, rvalue(Rvalue::Use, {value(*e.args[0])}));
            const int right = new_block(), done = new_block();
            if (op == "and") branch(copy_of(result), right, done);
            else branch(copy_of(result), done, right);
            start(right);
            assign(result, rvalue(Rvalue::Use, {value(*e.args[1])}));
            jump(done);
            start(done);
            return copy_of(result);
        }
        Operand a = value(*e.args[0]);
        Operand b = value(*e.args[1]);
        if (a.type->kind == TypeKind::Enum) {
            a = temp(int_, rvalue(Rvalue::Tag, {a}));
            b = temp(int_, rvalue(Rvalue::Tag, {b}));
        }
        return arithmetic(e.type, op, a, b, e.loc);
    }

    Operand arithmetic(const Type* type, const std::string& op, const Operand& a, const Operand& b,
                       Loc loc) {
        if (type->is_int()) {
            if (op == "/" || op == "%") check(Instruction::DivideByZero, b, loc);
            if (op == "<<" || op == ">>") check(Instruction::Shift, b, loc, 0, type);
        }
        if (type->kind == TypeKind::Str) return fresh(type, rvalue(Rvalue::Concat, {a, b}));
        return temp(type, rvalue(Rvalue::Binary, {a, b}, op));
    }

    Operand variant(const Expr& e, std::vector<Operand> items) {
        Rvalue r = rvalue(Rvalue::Variant, std::move(items));
        r.tag = e.tag;
        r.names = e.arg_names;
        return fresh(e.type, std::move(r));
    }

    Operand argument(const Expr& e, bool inout, bool take = false) {
        if (take) return consume(e);
        if (!inout) return value(e);
        Operand o = copy_of(place(e));
        o.kind = Operand::Ref;
        return o;
    }

    // The thread owns everything it is given: each argument is moved or copied.
    Operand spawn(const Expr& e) {
        Instruction i;
        i.kind = Instruction::Spawn;
        i.callee = e.cname;
        for (const auto& a : e.args) i.args.push_back(consume(*a));
        loc_ = e.loc;
        i.dest = local(e.type);
        i.has_dest = true;
        const Operand result = copy_of(i.dest);
        temps_.push_back(i.dest);
        emit(std::move(i));
        return result;
    }

    Operand indirect(const Expr& e) {
        Instruction i;
        i.kind = Instruction::Call;
        const Place held = lookup(e.cname, nullptr);
        i.value.args = {temp(held.type(), rvalue(Rvalue::Use, {copy_of(held)}))};
        for (const auto& a : e.args) i.args.push_back(value(*a));
        loc_ = e.loc;
        Operand result;
        if (e.type->kind != TypeKind::Void) {
            i.dest = local(e.type);
            i.has_dest = true;
            result = copy_of(i.dest);
            if (e.type->owns) temps_.push_back(i.dest);
        }
        emit(std::move(i));
        return result;
    }

    Operand join(const Expr& e) {
        Instruction i;
        i.kind = Instruction::Join;
        i.args.push_back(consume(*e.receiver));
        loc_ = e.loc;
        Operand result;
        if (e.type->kind != TypeKind::Void) {
            i.dest = local(e.type);
            i.has_dest = true;
            result = copy_of(i.dest);
            if (e.type->owns) temps_.push_back(i.dest);
        }
        emit(std::move(i));
        return result;
    }

    Operand call(const Expr& e) {
        if (e.spawn) return spawn(e);
        switch (e.callee) {
            case Callee::Join:
                return join(e);
            case Callee::Indirect:
                return indirect(e);
            case Callee::Asm: {
                Instruction i;
                i.kind = Instruction::Asm;
                i.callee = e.args[0]->text;
                emit(std::move(i));
                return {};
            }
            case Callee::ChannelNew:
                return fresh(e.type, rvalue(Rvalue::Channel, {}));
            case Callee::Send: {
                Instruction i;
                i.kind = Instruction::Send;
                Operand item = consume(*e.args[0]);
                i.args = {value(*e.receiver), item};
                loc_ = e.loc;
                emit(std::move(i));
                return {};
            }
            case Callee::Receive: {
                Operand channel = value(*e.receiver);
                Operand into = argument(*e.args[0], true);
                loc_ = e.loc;
                return temp(e.type, rvalue(Rvalue::Receive, {channel, into}));
            }
            case Callee::Close: {
                Instruction i;
                i.kind = Instruction::Close;
                i.args = {value(*e.receiver)};
                loc_ = e.loc;
                emit(std::move(i));
                return {};
            }
            case Callee::Print: {
                Instruction i;
                i.kind = Instruction::Print;
                for (const auto& a : e.args) i.args.push_back(value(*a));
                emit(std::move(i));
                return {};
            }
            case Callee::Len: {
                Operand of = value(*e.args[0]);  // keeps side effects of arrays
                if (of.type->kind == TypeKind::List || of.type->kind == TypeKind::Str)
                    return temp(e.type, rvalue(Rvalue::Len, {of}));
                return number(e.type, e.args[0]->type->length);
            }
            case Callee::ListNew:
                return fresh(e.type, rvalue(Rvalue::List, {}));
            case Callee::ListPush: {
                Instruction i;
                i.kind = Instruction::Push;
                Operand item = consume(*e.args[0]);
                i.args = {argument(*e.receiver, true), item};
                loc_ = e.loc;
                emit(std::move(i));
                return {};
            }
            case Callee::ListPop: {
                Operand list = argument(*e.receiver, true);
                loc_ = e.loc;
                return fresh(e.type, rvalue(Rvalue::Pop, {list}));
            }
            case Callee::Text: {
                Operand a = value(*e.args[0]);
                if (a.type->kind == TypeKind::Str) return consume(*e.args[0]);
                return fresh(e.type, rvalue(Rvalue::Text, {a}));
            }
            case Callee::AddressOf: {
                Operand of = argument(*e.args[0], true);
                loc_ = e.loc;
                return temp(e.type, rvalue(Rvalue::AddressOf, {of}));
            }
            case Callee::Pointer:
                return pointer(e);
            case Callee::Builtin:
                return builtin(e);
            case Callee::Clone:
                if (!e.type->owns) return value(*e.receiver);
                return fresh(e.type, rvalue(Rvalue::Clone, {value(*e.receiver)}));
            case Callee::Convert: {
                Operand a = value(*e.args[0]);
                if (e.type->is_int() && a.type->kind == TypeKind::Float)
                    check(Instruction::FloatRange, a, e.loc, 0, e.type);
                return temp(e.type, rvalue(Rvalue::Convert, {a}));
            }
            case Callee::Struct: {
                Rvalue r = rvalue(Rvalue::Struct, values(e));
                r.names = e.arg_names;
                return fresh(e.type, std::move(r));
            }
            case Callee::Variant:
                return variant(e, values(e));
            case Callee::Function:
            case Callee::Extern:
                break;
        }
        Instruction i;
        i.kind = Instruction::Call;
        i.callee = e.cname;
        i.external = e.callee == Callee::Extern;
        if (e.receiver) i.args.push_back(argument(*e.receiver, e.self_inout));
        // A call that changes something could change what a string argument looks at,
        // so such a call gets copies of its strings.
        bool changes = e.receiver && e.self_inout;
        for (char inout : e.arg_inout) changes = changes || inout;
        for (std::size_t n = 0; n < e.args.size(); ++n) {
            const bool take = take_[e.cname].count(n) != 0;
            if (changes && !take && !e.arg_inout[n] && e.args[n]->type->copies) {
                Operand copy = consume(*e.args[n]);
                if (copy.kind == Operand::Move) copy.kind = Operand::Copy;  // freed here later
                i.args.push_back(copy);
                continue;
            }
            i.args.push_back(argument(*e.args[n], e.arg_inout[n], take));
        }
        loc_ = e.loc;
        Operand result;
        if (e.type->kind != TypeKind::Void) {
            i.dest = local(e.type);
            i.has_dest = true;
            result = copy_of(i.dest);
            if (e.type->owns) temps_.push_back(i.dest);
        }
        emit(std::move(i));
        return result;
    }

    Operand builtin(const Expr& e) {
        std::string op = e.text;
        std::vector<Operand> args;
        if (e.receiver) args.push_back(value(*e.receiver));
        for (std::size_t i = 0; i < e.args.size(); ++i)
            args.push_back(argument(*e.args[i], e.arg_inout[i]));
        loc_ = e.loc;
        if (op.rfind("__", 0) == 0) op = op.substr(2);
        if (op == "hash") op = args[0].type->kind == TypeKind::Str ? "hash_str" : "hash_int";
        if (op == "input" && args.empty()) {
            Operand nothing;
            nothing.type = e.type;  // the empty string
            args.push_back(nothing);
        }
        Rvalue r = rvalue(Rvalue::Builtin, std::move(args), op);
        return fresh(e.type, std::move(r));
    }

    Operand pointer(const Expr& e) {
        if (!e.receiver)  // Ptr(address)
            return temp(e.type, rvalue(Rvalue::Convert, {value(*e.args[0])}));
        std::vector<Operand> args{value(*e.receiver)};
        for (const auto& a : e.args) args.push_back(value(*a));
        loc_ = e.loc;
        const std::string& op = e.text;
        if (op == "address") return temp(e.type, rvalue(Rvalue::Convert, args));
        if (op == "write" || op == "volatile_write" || op == "atomic_store") {
            Instruction i;
            i.kind = Instruction::Store;
            i.callee = op;
            i.args = std::move(args);
            emit(std::move(i));
            return {};
        }
        return temp(e.type, rvalue(Rvalue::Pointer, std::move(args), op));
    }

    // ---- statements ----

    void block(const dust::Block& body) {
        push_scope();
        for (const auto& s : body) statement(*s);
        pop_scope();
    }

    void push_scope() {
        scopes_.emplace_back();
        owned_.emplace_back();
    }
    void pop_scope() {
        for (std::size_t i = owned_.back().size(); i > 0; --i) drop(owned_.back()[i - 1]);
        owned_.pop_back();
        scopes_.pop_back();
    }

    // The new name is bound after its initial value has been computed.
    void declare(const Stmt& s) {
        Operand v = consume(*s.value);
        Place p = local(s.type, s.cname.substr(2));
        loc_ = s.loc;
        assign(p, rvalue(Rvalue::Use, {v}));
        scopes_.back()[s.cname] = p;
        if (s.type->owns) owned_.back().push_back(p);
    }

    // Temporaries live until the end of the statement that made them.
    void statement(const Stmt& s) {
        const std::size_t mark = temps_.size();
        loc_ = s.loc;
        lower(s);
        loc_ = s.loc;
        release(mark);
    }

    void lower(const Stmt& s) {
        switch (s.kind) {
            case StmtKind::Expr:
                value(*s.value);
                break;
            case StmtKind::Constant:
                declare(s);
                break;
            case StmtKind::Assign:
                if (s.declares) {
                    declare(s);
                } else {
                    Place target = place(*s.target);
                    Operand v = s.op == "=" ? consume(*s.value) : value(*s.value);
                    loc_ = s.loc;
                    if (s.op != "=") {
                        Operand old = temp(s.type, rvalue(Rvalue::Use, {copy_of(target)}));
                        v = arithmetic(s.type, s.op.substr(0, s.op.size() - 1), old, v, s.loc);
                        if (v.type->owns) v.kind = Operand::Move;
                    }
                    if (s.type->owns) drop(target);  // the old value goes away
                    assign(target, rvalue(Rvalue::Use, {v}));
                }
                break;
            case StmtKind::If:
                conditional(s);
                break;
            case StmtKind::While: {
                const int head = new_block(), body = new_block(), done = new_block();
                jump(head);
                start(head);
                const std::size_t mark = temps_.size();
                Operand c = value(*s.value);
                release(mark);  // the condition runs again, so free its values now
                branch(c, body, done);
                start(body);
                loops_.push_back({head, done, owned_.size(), temps_.size()});
                block(s.body);
                loops_.pop_back();
                jump(head);
                start(done);
                break;
            }
            case StmtKind::For:
                for_loop(s);
                break;
            case StmtKind::Return: {
                Operand v;
                if (s.value) v = consume(*s.value);
                // The returned value now belongs to the caller: do not free it.
                if (v.kind == Operand::Move)
                    for (std::size_t i = temps_.size(); i > 0; --i)
                        if (temps_[i - 1].local == v.place.local) {
                            temps_.erase(temps_.begin() + static_cast<std::ptrdiff_t>(i - 1));
                            break;
                        }
                loc_ = s.loc;
                drop_from(0, 0);
                if (s.value) {
                    here().end.value = v;
                    here().end.has_value = true;
                }
                here().end.loc = s.loc;
                terminate(Terminator::Return);
                dead();
                break;
            }
            case StmtKind::Break:
                drop_from(loops_.back().scopes, loops_.back().temps);
                jump(loops_.back().done);
                dead();
                break;
            case StmtKind::Continue:
                drop_from(loops_.back().scopes, loops_.back().temps);
                jump(loops_.back().again);
                dead();
                break;
            case StmtKind::Pass:
                break;
            case StmtKind::Match:
                match(s);
                break;
            case StmtKind::Unsafe:
                for (const auto& inner : s.body) statement(*inner);
                break;
        }
    }

    void conditional(const Stmt& s) {
        Operand c = value(*s.value);
        const int then = new_block(), otherwise = new_block(), done = new_block();
        branch(c, then, otherwise);
        start(then);
        block(s.body);
        jump(done);
        start(otherwise);
        block(s.orelse);
        jump(done);
        start(done);
    }

    // for x in list. The list is seen through a borrowing local that is read again
    // at every turn, so for the borrow checker it is borrowed until the loop ends.
    void for_each(const Stmt& s) {
        const Expr& source = *s.value;
        const Type* of = source.type;
        const bool list = of->kind == TypeKind::List;
        const bool named = source.kind == ExprKind::Name || source.kind == ExprKind::Index ||
                           (source.kind == ExprKind::Field && !source.variant);
        push_scope();  // for a list that only the loop holds
        Place walked;
        // A function called in the loop may change a global, and the borrow
        // checker follows only locals: owned elements are walked in a copy.
        const Expr* root = &source;
        while (root->kind == ExprKind::Index || root->kind == ExprKind::Field)
            root = root->args[0].get();
        const bool global = named && of->owns && place(*root).local < 0;
        if (!named || global) {
            Operand made = consume(source);  // a list from a call, for example
            walked = local(of);
            assign(walked, rvalue(Rvalue::Use, {made}));
            if (of->owns) owned_.back().push_back(walked);
        } else if (list) {
            const Place origin = place(source);
            walked = local(of);
            out_.locals.back().borrowed = true;
            out_.locals.back().walked = true;
            assign(walked, rvalue(Rvalue::Use, {copy_of(origin)}));
        } else {
            walked = place(source);  // an array stays where it is: its length is fixed
        }
        Place counter = local(int_);
        assign(counter, rvalue(Rvalue::Use, {number(int_, 0)}));
        const int head = new_block(), body = new_block(), step = new_block(), done = new_block();
        jump(head);
        start(head);
        Operand length = list ? temp(int_, rvalue(Rvalue::Len, {copy_of(walked)}))
                              : number(int_, of->length);
        Operand more = temp(bool_, rvalue(Rvalue::Binary, {copy_of(counter), length}, "<"));
        branch(more, body, done);
        start(body);
        push_scope();
        Place at = walked;
        at.path.push_back({Projection::Index, "", counter.local, 0, of->elem, list, s.loc});
        Place variable = local(of->elem, s.name);
        out_.locals.back().borrowed = of->elem->owns;
        out_.locals.back().element = true;
        loc_ = s.loc;
        assign(variable, rvalue(Rvalue::Use, {copy_of(at)}));
        scopes_.back()[s.cname] = variable;
        loops_.push_back({step, done, owned_.size(), temps_.size()});
        block(s.body);
        loops_.pop_back();
        pop_scope();
        jump(step);
        start(step);
        assign(counter, rvalue(Rvalue::Binary, {copy_of(counter), number(int_, 1)}, "+"));
        jump(head);
        start(done);
        pop_scope();
    }

    void for_loop(const Stmt& s) {
        if (!s.end) return for_each(s);
        Operand first = value(*s.value);
        Operand last = value(*s.end);
        Place counter = local(s.type);
        assign(counter, rvalue(Rvalue::Use, {first}));
        const int head = new_block(), body = new_block(), step = new_block(), done = new_block();
        jump(head);
        start(head);
        Operand more = temp(bool_, rvalue(Rvalue::Binary, {copy_of(counter), last}, "<"));
        branch(more, body, done);
        start(body);
        push_scope();
        Place variable = local(s.type, s.name);
        assign(variable, rvalue(Rvalue::Use, {copy_of(counter)}));
        scopes_.back()[s.cname] = variable;
        loops_.push_back({step, done, owned_.size(), temps_.size()});
        block(s.body);
        loops_.pop_back();
        pop_scope();
        jump(step);
        start(step);
        // counter < last here, so adding one cannot wrap.
        assign(counter, rvalue(Rvalue::Binary, {copy_of(counter), number(s.type, 1)}, "+"));
        jump(head);
        start(done);
    }

    // A chain of tests. The checker proved the cases exhaustive, so the last one
    // needs no test.
    void match(const Stmt& s) {
        Operand subject = value(*s.value);
        if (subject.kind == Operand::Const)
            subject = temp(subject.type, rvalue(Rvalue::Use, {subject}));
        const Type* type = subject.type;
        const bool integers = type->is_int();
        Operand tested = integers ? subject : temp(int_, rvalue(Rvalue::Tag, {subject}));
        const int done = new_block();
        for (std::size_t i = 0; i < s.arms.size(); ++i) {
            const Arm& a = s.arms[i];
            int next = -1;
            if (i + 1 != s.arms.size()) {
                Operand wanted = number(tested.type, integers ? a.value
                                                              : static_cast<std::uint64_t>(a.tag));
                wanted.negative = integers && a.negative;
                Operand same = temp(bool_, rvalue(Rvalue::Binary, {tested, wanted}, "=="));
                const int arm = new_block();
                next = new_block();
                branch(same, arm, next);
                start(arm);
            }
            push_scope();
            for (std::size_t j = 0; j < a.bindings.size(); ++j) {
                if (a.bindings[j] == "_") continue;
                Place source = subject.place;
                source.path.push_back(
                    {Projection::Payload, a.fields[j].first, -1, a.tag, a.fields[j].second, false, {}});
                Place bound = local(a.fields[j].second, a.bindings[j]);
                out_.locals.back().borrowed = a.fields[j].second->owns;
                assign(bound, rvalue(Rvalue::Use, {copy_of(source)}));
                scopes_.back()["v_" + a.bindings[j]] = bound;
            }
            block(a.body);
            pop_scope();
            jump(done);
            if (next >= 0) start(next);
        }
        start(done);
    }
};

}  // namespace

Program lower(const dust::Program& program) {
    const Type* bool_type = nullptr;
    const Type* int_type = nullptr;
    for (const auto& t : program.types) {
        if (t->kind == TypeKind::Bool) bool_type = t.get();
        if (t->is_int() && t->is_signed && t->bits == 64) int_type = t.get();
    }
    Program out;
    Takes takes;
    std::vector<const dust::Function*> all;
    auto add = [&](const dust::Function& f) {
        const std::size_t self = f.is_method ? 1 : 0;
        for (std::size_t i = self; i < f.params.size(); ++i)
            if (f.params[i].take) takes[f.cname].insert(i - self);
        all.push_back(&f);
    };
    for (const Module& m : program.modules) {
        for (const auto& f : m.functions)
            if (f.type_params.empty()) add(f);
        for (const auto& s : m.structs)
            if (s.type_params.empty())
                for (const auto& f : s.methods) add(f);
    }
    for (const auto& f : program.instances) add(*f);
    for (const dust::Function* f : all)
        out.functions.push_back(Builder(bool_type, int_type, takes).run(*f));
    out.entry = static_cast<int>(out.functions.size());
    out.functions.push_back(Builder(bool_type, int_type, takes).entry(program.modules[0]));
    out.functions.back().result = program.types.front().get();  // "nothing"
    return out;
}

}  // namespace dust::mir
