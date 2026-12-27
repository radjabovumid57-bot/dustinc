#include "checker.hpp"
#include "clone.hpp"

#include <algorithm>
#include <tuple>
#include <map>
#include <memory>
#include <set>

namespace dust {
namespace {

constexpr std::uint64_t kMaxTypeBytes = 1u << 19;  // values live on the stack

struct Symbol {
    const Type* type = nullptr;
    std::string cname;
    const char* readonly = nullptr;  // why it cannot be assigned, or null
    bool is_param = false;
    bool is_inout = false;
    bool is_take = false;
    bool is_global = false;
    bool has_const_value = false;  // integer constant usable as an array length
    std::uint64_t const_value = 0;
    // An integer constant written without a type takes any integer type it fits.
    bool adapts = false;
    bool negative = false;     // the value of an adapting constant is -magnitude
    std::uint64_t magnitude = 0;
};

using Key = std::pair<int, std::string>;  // module, name

struct TypeDecl {
    int module = 0;
    StructDecl* structure = nullptr;
    EnumDecl* enumeration = nullptr;
    const Type* type = nullptr;
    bool resolving = false;

    const std::vector<std::string>& type_params() const {
        return structure ? structure->type_params : enumeration->type_params;
    }
    const Bounds& bounds() const { return structure ? structure->bounds : enumeration->bounds; }
    bool generic() const { return !type_params().empty(); }
};

using Binds = std::map<std::string, const Type*>;  // type parameter -> type
using TypeArgs = std::vector<const Type*>;

// A type that must satisfy a trait, checked once all methods are known.
struct Promise {
    const Type* type = nullptr;
    std::string trait;
    int module = 0;  // where the trait name is looked up
    Loc loc;
};

struct Instance {  // of a generic struct or enum
    TypeDecl* decl = nullptr;
    TypeArgs args;
};

// A function body still to be checked, with the meaning of its type parameters.
struct Job {
    Function* function = nullptr;
    const Type* self = nullptr;
    int module = 0;
    Binds binds;
    std::string shown;
};

// One argument of a call and the type written for it in the declaration.
struct Slot {
    Expr* arg = nullptr;
    const TypeExpr* type = nullptr;
    const std::string* label = nullptr;
};

struct FunctionDecl {
    Function* function = nullptr;
    bool external = false;
    int module = 0;
};

bool static_value(const Expr& e) {
    switch (e.kind) {
        case ExprKind::Int:
        case ExprKind::Float:
        case ExprKind::String:
        case ExprKind::Bool:
            return true;
        case ExprKind::Unary:
            return e.text == "-" &&
                   (e.args[0]->kind == ExprKind::Int || e.args[0]->kind == ExprKind::Float);
        case ExprKind::Array:
            for (const auto& item : e.args)
                if (!static_value(*item)) return false;
            return !e.args.empty();
        case ExprKind::Repeat:
            return static_value(*e.args[0]);
        default:
            return false;
    }
}

bool is_comparison(const std::string& op) {
    return op == "==" || op == "!=" || op == "<" || op == ">" || op == "<=" || op == ">=";
}

// Looks for a "break" that leaves the loop whose body this is.
bool has_break(const Block& block) {
    for (const auto& s : block) {
        if (s->kind == StmtKind::Break) return true;
        if ((s->kind == StmtKind::If || s->kind == StmtKind::Unsafe) &&
            (has_break(s->body) || has_break(s->orelse)))
            return true;
        for (const Arm& a : s->arms)
            if (has_break(a.body)) return true;
    }
    return false;
}

bool always_returns(const Block& block) {
    for (const auto& s : block) {
        if (s->kind == StmtKind::Return) return true;
        if (s->kind == StmtKind::If && always_returns(s->body) && always_returns(s->orelse))
            return true;
        if (s->kind == StmtKind::Unsafe && always_returns(s->body)) return true;
        if (s->kind == StmtKind::While && s->value->kind == ExprKind::Bool && s->value->value &&
            !has_break(s->body))
            return true;
        if (s->kind == StmtKind::Match) {  // checked to be exhaustive
            bool all = true;
            for (const Arm& a : s->arms) all = all && always_returns(a.body);
            if (all) return true;
        }
    }
    return false;
}

// Names the C code generator uses for itself.
bool clashes_with_generated(const std::string& name) {
    for (const char* prefix : {"dust_", "f_", "g_", "s_", "v_", "mth"})
        if (name.rfind(prefix, 0) == 0) return true;
    if (name.size() > 1 && (name[0] == 't' || name[0] == 'i'))
        return name.find_first_not_of("0123456789", 1) == std::string::npos;
    return name == "main";
}

class Checker {
public:
    explicit Checker(Program& program) : prog_(program) {}

    void run() {
        builtin_types();
        for (int m : prog_.order) declare_names(m);
        for (int m : prog_.order) collect_globals(m);
        for (auto& [key, decl] : types_)
            if (!decl.generic()) resolve_decl(decl, key.second, {1, 1, key.first});
        for (int m : prog_.order) signatures(m);
        ready_ = true;
        finish_methods();
        infer_self();
        check_bound_names();
        mod_ = 0;
        check_top();
        for (int m : prog_.order) bodies(m);
        instance_bodies();
        if (!errors_.empty()) stop();
        check_promises();
    }

private:
    // Errors in one statement do not stop the others from being checked.
    std::vector<CompileError> errors_;
    std::set<std::string> broken_;  // names whose declaration had an error
    std::string context_;           // added to errors inside a generic instance

    [[noreturn]] void stop() {
        std::stable_sort(errors_.begin(), errors_.end(),
                         [](const CompileError& a, const CompileError& b) {
                             return std::tie(a.loc.file, a.loc.line, a.loc.col) <
                                    std::tie(b.loc.file, b.loc.line, b.loc.col);
                         });
        throw CompileErrors{std::move(errors_)};
    }

    void record(CompileError error) {
        // A name that could not be declared would be reported again at every use.
        if (error.message.find("undefined") != std::string::npos ||
            error.message.find("unknown") != std::string::npos)
            for (const std::string& name : broken_)
                if (error.message.find("'" + name + "'") != std::string::npos) return;
        error.message += context_;
        for (const CompileError& seen : errors_)
            if (seen.loc.file == error.loc.file && seen.loc.line == error.loc.line &&
                seen.message == error.message)
                return;
        errors_.push_back(std::move(error));
        if (errors_.size() >= kMaxErrors) stop();
    }

    // Checks one statement; after an error the checker is as it was before it.
    void guarded(Stmt& s) {
        const std::size_t scopes = scopes_.size();
        const int loops = loop_depth_, unsafe = unsafe_depth_, instances = instance_depth_;
        const int module_before = mod_;
        const Binds binds = binds_;
        try {
            statement(s);
        } catch (CompileError& error) {
            scopes_.resize(scopes);
            loop_depth_ = loops;
            unsafe_depth_ = unsafe;
            instance_depth_ = instances;
            mod_ = module_before;
            binds_ = binds;
            const std::string name = s.kind == StmtKind::Constant ? s.name
                                     : s.kind == StmtKind::Assign &&
                                             s.target->kind == ExprKind::Name
                                         ? s.target->text
                                         : "";
            // The mistake is recorded first: a name marked as broken hides the
            // messages about it, and this one must not hide itself.
            record(std::move(error));
            if (!name.empty()) broken_.insert(name);
        }
    }

    // A whole body: errors outside its statements are collected too.
    void guarded(Function& f) {
        try {
            function(f);
        } catch (CompileError& error) {
            scopes_.clear();
            closures_.clear();
            current_ = nullptr;
            loop_depth_ = unsafe_depth_ = 0;
            record(std::move(error));
        }
    }

    Program& prog_;
    int mod_ = 0;  // module being checked
    std::map<std::string, const Type*> named_;  // built-in types
    std::map<std::pair<const Type*, std::uint64_t>, const Type*> arrays_;
    std::map<const Type*, const Type*> lists_;
    std::map<const Type*, const Type*> tasks_;
    std::map<const Type*, const Type*> channels_;
    std::map<std::pair<std::vector<const Type*>, const Type*>, const Type*> function_types_;
    std::map<const Type*, const Type*> pointers_;
    std::map<Key, TypeDecl> types_;
    std::map<Key, FunctionDecl> functions_;
    std::map<std::pair<const Type*, std::string>, Function*> methods_;
    std::map<Key, Symbol> globals_;
    std::vector<std::map<std::string, Symbol>> scopes_;
    struct Closure;
    std::vector<Closure*> closures_;  // innermost last
    int lambdas_ = 0;
    std::set<std::string>* pending_ = nullptr;
    Function* current_ = nullptr;
    int loop_depth_ = 0;
    int unsafe_depth_ = 0;
    int method_count_ = 0;
    Binds binds_;  // type parameters of the instance being resolved or checked
    std::map<std::pair<const TypeDecl*, TypeArgs>, const Type*> type_instances_;
    std::map<const Type*, Instance> origins_;
    std::map<std::pair<const Function*, TypeArgs>, Function*> function_instances_;
    std::vector<Job> pending_methods_;  // signatures not yet resolved
    std::vector<Job> jobs_;             // bodies not yet checked
    int instance_count_ = 0;
    int instance_depth_ = 0;
    bool ready_ = false;  // signatures of ordinary functions are resolved
    std::map<Key, TraitDecl*> traits_;
    std::vector<Promise> promises_;
    bool finishing_ = false;
    const Type* void_ = nullptr;
    const Type* bool_ = nullptr;
    const Type* int_ = nullptr;
    const Type* float_ = nullptr;
    const Type* str_ = nullptr;

    Module& module() { return prog_.modules[static_cast<std::size_t>(mod_)]; }

    std::string prefix(char kind) const {
        return std::string(1, kind) + (mod_ ? std::to_string(mod_) : "") + "_";
    }

    Type* new_type(TypeKind kind, std::string name, std::string cname, std::uint64_t size) {
        prog_.types.push_back(std::make_unique<Type>());
        Type* t = prog_.types.back().get();
        t->kind = kind;
        t->name = std::move(name);
        t->cname = std::move(cname);
        t->size = size;
        return t;
    }

    void builtin_types() {
        void_ = new_type(TypeKind::Void, "nothing", "void", 0);
        bool_ = named_["bool"] = new_type(TypeKind::Bool, "bool", "bool", 1);
        Type* text = new_type(TypeKind::Str, "str", "dust_str", 24);
        text->owns = text->copies = true;
        str_ = named_["str"] = named_["string"] = text;
        for (int bits : {8, 16, 32, 64}) {
            for (bool is_signed : {true, false}) {
                std::string name = (is_signed ? "i" : "u") + std::to_string(bits);
                std::string cname =
                    std::string(is_signed ? "int" : "uint") + std::to_string(bits) + "_t";
                Type* t = new_type(TypeKind::Int, name, cname, bits / 8);
                t->bits = bits;
                t->is_signed = is_signed;
                named_[name] = t;
            }
        }
        int_ = named_["int"] = named_["i64"];
        Type* f32 = new_type(TypeKind::Float, "f32", "float", 4);
        f32->bits = 32;
        Type* f64 = new_type(TypeKind::Float, "f64", "double", 8);
        f64->bits = 64;
        named_["f32"] = f32;
        float_ = named_["f64"] = named_["float"] = f64;
    }

    // ---- names ----

    bool reserved(const std::string& name) const {
        return name == "print" || name == "len" || name == "_" || name == "List" ||
               name == "Ptr" || name == "address_of" || name == "Task" || name == "Channel" ||
               name.rfind("__", 0) == 0 ||
               named_.count(name);
    }

    // The module an alias refers to in the current module, or -1.
    int imported(const std::string& alias) {
        for (const Import& i : module().imports)
            if (i.path.back() == alias) return i.module;
        return -1;
    }

    bool taken(const std::string& name) {
        Key key{mod_, name};
        return reserved(name) || types_.count(key) || functions_.count(key) || traits_.count(key) ||
               imported(name) >= 0;
    }

    void check_free_name(const std::string& name, Loc loc) {
        if (taken(name)) fail(loc, "name '" + name + "' is already taken");
    }

    // For locals and parameters: a call never looks at variables, so the name of
    // a function is free to use.
    void check_local_name(const std::string& name, Loc loc) {
        if (reserved(name) || types_.count({mod_, name}) || traits_.count({mod_, name}) ||
            imported(name) >= 0)
            fail(loc, "name '" + name + "' is already taken");
    }

    void declare_names(int m) {
        mod_ = m;
        Module& mod = module();
        std::set<std::string> aliases;
        for (const Import& i : mod.imports)
            if (reserved(i.path.back()) || !aliases.insert(i.path.back()).second)
                fail(i.loc, "name '" + i.path.back() + "' is already taken");
        for (auto& s : mod.structs) {
            check_free_name(s.name, s.loc);
            check_type_params(s.type_params);
            types_[{m, s.name}] = {m, &s, nullptr, nullptr, false};
        }
        for (auto& e : mod.enums) {
            check_free_name(e.name, e.loc);
            check_type_params(e.type_params);
            types_[{m, e.name}] = {m, nullptr, &e, nullptr, false};
        }
        for (auto& t : mod.traits) {
            check_free_name(t.name, t.loc);
            traits_[{m, t.name}] = &t;
        }
        for (auto& f : mod.functions) {
            check_free_name(f.name, f.loc);
            f.cname = prefix('f') + f.name;
            check_type_params(f.type_params);
            functions_[{m, f.name}] = {&f, false, m};
        }
        for (auto& e : mod.externs) {
            Function& f = e.function;
            check_free_name(f.name, f.loc);
            if (clashes_with_generated(f.name))
                fail(f.loc, "external name '" + f.name + "' is reserved by the compiler");
            f.cname = f.name;
            functions_[{m, f.name}] = {&f, true, m};
        }
    }

    // Constants and top-level variables with a constant initializer are visible everywhere.
    void collect_globals(int m) {
        mod_ = m;
        std::set<std::string> seen;
        for (auto& s : module().top) {
            bool constant = s->kind == StmtKind::Constant;
            bool assign = s->kind == StmtKind::Assign && s->op == "=" &&
                          s->target->kind == ExprKind::Name;
            if (!constant && !assign) {
                if (m != 0) fail(s->loc, "an imported module cannot have top-level code");
                continue;
            }
            const std::string name = constant ? s->name : s->target->text;
            if (!seen.insert(name).second) {
                if (constant || m != 0) fail(s->loc, "name '" + name + "' is already declared");
                continue;
            }
            if (!static_value(*s->value)) {
                if (constant) fail(s->value->loc, "a top-level constant needs a literal value");
                if (m != 0) fail(s->value->loc, "a module variable needs a literal value");
                continue;
            }
            check_free_name(name, s->loc);
            const Type* declared = s->annotation ? resolve(*s->annotation) : nullptr;
            const Type* type = value_of(*s->value, declared);
            if (type->kind == TypeKind::List)
                fail(s->value->loc, "a List cannot be a module variable; use an array [T; N]");
            Symbol sym;
            sym.type = type;
            sym.cname = prefix('g') + name;
            sym.is_global = true;
            if (constant) {
                sym.readonly = "it is a constant";
                if (type->is_int() && s->value->kind == ExprKind::Int) {
                    sym.has_const_value = true;
                    sym.const_value = s->value->value;
                }
                const Expr& v = *s->value;
                const bool negated = v.kind == ExprKind::Unary && v.text == "-";
                const Expr& number = negated ? *v.args[0] : v;
                if (!declared && type->is_int() && number.kind == ExprKind::Int) {
                    sym.adapts = true;
                    sym.negative = negated;
                    sym.magnitude = number.value;
                }
            }
            s->declares = true;
            s->is_static = true;
            s->type = type;
            s->cname = sym.cname;
            if (assign) {
                s->target->type = type;
                s->target->cname = sym.cname;
                s->name = name;
            }
            globals_[{m, name}] = sym;
        }
    }

    // ---- types ----

    const Type* array_of(const Type* elem, std::uint64_t length, Loc loc) {
        if (length == 0) fail(loc, "array length must be at least 1");
        if (length > kMaxTypeBytes / elem->size) fail(loc, "array is too large for the stack");
        const Type*& found = arrays_[{elem, length}];
        if (found) return found;
        Type* t = new_type(TypeKind::Array,
                           "[" + elem->name + "; " + std::to_string(length) + "]",
                           "dust_array" + std::to_string(prog_.aggregates.size()),
                           elem->size * length);
        t->elem = elem;
        t->length = length;
        t->owns = elem->owns;
        t->copies = elem->copies;
        t->unique = elem->unique;
        prog_.aggregates.push_back(t);
        return found = t;
    }

    const Type* list_of(const Type* elem) {
        const Type*& found = lists_[elem];
        if (found) return found;
        Type* t = new_type(TypeKind::List, "List<" + elem->name + ">",
                           "dust_list" + std::to_string(prog_.aggregates.size()), 24);
        t->elem = elem;
        t->owns = true;
        t->unique = elem->unique;
        prog_.aggregates.push_back(t);
        return found = t;
    }

    // The handle of a thread whose function returns `result`.
    const Type* task_of(const Type* result) {
        const Type*& found = tasks_[result];
        if (found) return found;
        Type* t = new_type(TypeKind::Task, "Task<" + result->name + ">",
                           "dust_task" + std::to_string(prog_.aggregates.size()), 8);
        t->elem = result;
        t->owns = true;
        t->unique = true;
        prog_.aggregates.push_back(t);
        return found = t;
    }

    static bool holds_pointer(const Type* t) {
        if (t->kind == TypeKind::Pointer) return true;
        if (t->elem && holds_pointer(t->elem)) return true;
        for (const auto& field : t->fields)
            if (holds_pointer(field.second)) return true;
        for (const auto& variant : t->variants)
            for (const auto& field : variant.second)
                if (holds_pointer(field.second)) return true;
        return false;
    }

    const Type* function_type(const std::vector<const Type*>& params, const Type* result) {
        const Type*& found = function_types_[{params, result}];
        if (found) return found;
        std::string shown = "function(";
        for (std::size_t i = 0; i < params.size(); ++i) shown += (i ? ", " : "") + params[i]->name;
        shown += ")";
        if (result != void_) shown += " -> " + result->name;
        Type* t = new_type(TypeKind::Function, shown,
                           "dust_fn" + std::to_string(prog_.aggregates.size()), 8);
        t->params = params;
        t->elem = result;
        t->owns = t->copies = true;  // the captured values, shared by copies
        prog_.aggregates.push_back(t);
        return found = t;
    }

    // The name of a function used as a value.
    const Type* function_value(Expr& e, const FunctionDecl& decl) {
        const Function& f = *decl.function;
        if (decl.external) fail(e.loc, "a C function cannot be used as a value");
        if (!f.type_params.empty()) fail(e.loc, "a generic function cannot be used as a value");
        std::vector<const Type*> params;
        for (const Param& p : f.params) {
            if (p.inout || p.take)
                fail(e.loc, "a function with 'inout' or 'take' parameters cannot be used as a value");
            params.push_back(p.type);
        }
        e.kind = ExprKind::Name;
        e.args.clear();
        e.function_ref = true;
        e.cname = f.cname;
        return function_type(params, f.result);
    }

    // A queue that threads share. Copies of the handle are the same channel.
    const Type* channel_of(const Type* elem, Loc loc) {
        if (holds_pointer(elem)) fail(loc, "a pointer cannot be sent to another thread");
        const Type*& found = channels_[elem];
        if (found) return found;
        Type* t = new_type(TypeKind::Channel, "Channel<" + elem->name + ">",
                           "dust_chan" + std::to_string(prog_.aggregates.size()), 8);
        t->elem = elem;
        t->owns = t->copies = true;
        prog_.aggregates.push_back(t);
        return found = t;
    }

    const Type* pointer_to(const Type* elem, Loc loc) {
        if (elem->owns) fail(loc, "a pointer cannot point to a value that owns memory");
        const Type*& found = pointers_[elem];
        if (found) return found;
        Type* t = new_type(TypeKind::Pointer, "Ptr<" + elem->name + ">", elem->cname + "*", 8);
        t->elem = elem;
        return found = t;
    }

    std::uint64_t array_length(const Expr& size) {
        if (size.kind == ExprKind::Int) return size.value;
        const Symbol* sym = nullptr;
        if (size.kind == ExprKind::Name) {
            auto it = globals_.find({mod_, size.text});
            if (it != globals_.end()) sym = &it->second;
        } else if (size.kind == ExprKind::Field && size.args[0]->kind == ExprKind::Name) {
            auto it = globals_.find({imported(size.args[0]->text), size.text});
            if (it != globals_.end()) sym = &it->second;
        }
        if (!sym || !sym->has_const_value)
            fail(size.loc, "array length must be an integer literal or constant");
        return sym->const_value;
    }

    const Type* resolve(const TypeExpr& t) {
        if (t.function) {
            std::vector<const Type*> params;
            for (const auto& a : t.args) params.push_back(resolve(*a));
            return function_type(params, t.result ? resolve(*t.result) : void_);
        }
        if (t.elem) {
            const Type* elem = resolve(*t.elem);
            return array_of(elem, array_length(*t.size), t.size->loc);
        }
        if (t.name == "List") {
            if (t.args.size() != 1) fail(t.loc, "'List' needs 1 type argument(s)");
            return list_of(resolve(*t.args[0]));
        }
        if (t.name == "Channel") {
            if (t.args.size() != 1) fail(t.loc, "'Channel' needs 1 type argument(s)");
            return channel_of(resolve(*t.args[0]), t.loc);
        }
        if (t.name == "Task") {
            if (t.args.size() != 1) fail(t.loc, "'Task' needs 1 type argument(s)");
            return task_of(resolve(*t.args[0]));
        }
        if (t.name == "Ptr") {
            if (t.args.size() != 1) fail(t.loc, "'Ptr' needs 1 type argument(s)");
            return pointer_to(resolve(*t.args[0]), t.loc);
        }
        auto dot = t.name.find('.');
        if (dot == std::string::npos) {
            const Type* simple = nullptr;
            auto bound = binds_.find(t.name);
            if (bound != binds_.end()) simple = bound->second;
            auto builtin = named_.find(t.name);
            if (builtin != named_.end()) simple = builtin->second;
            if (simple) {
                if (!t.args.empty()) fail(t.loc, "'" + t.name + "' does not take type arguments");
                return simple;
            }
        }
        Key key{mod_, t.name};
        if (dot != std::string::npos) key = {imported(t.name.substr(0, dot)), t.name.substr(dot + 1)};
        auto it = types_.find(key);
        if (it == types_.end()) fail(t.loc, "unknown type '" + t.name + "'");
        TypeDecl& decl = it->second;
        if (!decl.generic()) {
            if (!t.args.empty()) fail(t.loc, "'" + t.name + "' does not take type arguments");
            return resolve_decl(decl, key.second, t.loc);
        }
        if (t.args.size() != decl.type_params().size())
            fail(t.loc, "'" + t.name + "' needs " + std::to_string(decl.type_params().size()) +
                            " type argument(s)");
        TypeArgs args;
        for (const auto& a : t.args) args.push_back(resolve(*a));
        return instantiate_type(decl, key.second, args, t.loc);
    }

    Fields resolve_fields(std::vector<Param>& params, std::uint64_t& size) {
        Fields fields;
        std::set<std::string> seen;
        for (auto& f : params) {
            if (!seen.insert(f.name).second) fail(f.loc, "duplicate field '" + f.name + "'");
            f.type = resolve(*f.annotation);
            size += f.type->size;
            if (size > kMaxTypeBytes) fail(f.loc, "type is too large for the stack");
            fields.emplace_back(f.name, f.type);
        }
        return fields;
    }

    const Type* resolve_decl(TypeDecl& decl, const std::string& name, Loc loc) {
        if (decl.type) return decl.type;
        if (decl.resolving) fail(loc, "type '" + name + "' contains itself");
        decl.resolving = true;
        const int saved = mod_;
        Binds outer;
        outer.swap(binds_);
        mod_ = decl.module;
        const std::string shown = mod_ ? module().name + "." + name : name;
        const Type* type = build_type(decl, shown, prefix('s') + name);
        mod_ = saved;
        binds_.swap(outer);
        return decl.type = type;
    }

    const Type* instantiate_type(TypeDecl& decl, const std::string& name, const TypeArgs& args,
                                 Loc loc) {
        auto key = std::make_pair(static_cast<const TypeDecl*>(&decl), args);
        auto found = type_instances_.find(key);
        if (found != type_instances_.end()) {
            if (!found->second) fail(loc, "type '" + name + "' contains itself");
            return found->second;
        }
        limit_instances(loc);
        promise(decl.bounds(), args, decl.module, loc);
        type_instances_[key] = nullptr;
        const int saved = mod_;
        Binds outer = binds_;
        mod_ = decl.module;
        binds_ = bind(decl.type_params(), args);
        const std::string shown = (mod_ ? module().name + "." : "") + name + angle(args);
        ++instance_depth_;
        const Type* type =
            build_type(decl, shown, "sg" + std::to_string(++instance_count_) + "_" + name);
        --instance_depth_;
        type_instances_[key] = type;
        origins_[type] = {&decl, args};
        if (decl.structure) {
            std::set<std::string> seen;
            for (auto& field : decl.structure->fields) seen.insert(field.name);
            for (auto& method : decl.structure->methods) {
                if (!seen.insert(method.name).second)
                    fail(method.loc, "name '" + method.name + "' is already used in " + shown);
                Function* copy = keep(clone(method));
                copy->cname = "mth" + std::to_string(++method_count_) + "_" + copy->name;
                pending_methods_.push_back(
                    {copy, type, mod_, binds_, shown + "." + copy->name});
            }
        }
        mod_ = saved;
        binds_ = outer;
        if (ready_) finish_methods();
        return type;
    }

    const Type* build_type(TypeDecl& decl, const std::string& shown, const std::string& cname) {
        std::uint64_t size = 0;
        Fields fields;
        std::vector<std::pair<std::string, Fields>> variants;
        if (decl.structure) {
            if (decl.structure->fields.empty())
                fail(decl.structure->loc, "a struct needs at least one field");
            fields = resolve_fields(decl.structure->fields, size);
        } else {
            if (decl.enumeration->variants.empty())
                fail(decl.enumeration->loc, "an enum needs at least one variant");
            std::set<std::string> seen;
            std::uint64_t largest = 0;
            for (auto& v : decl.enumeration->variants) {
                if (!seen.insert(v.name).second) fail(v.loc, "duplicate variant '" + v.name + "'");
                std::uint64_t bytes = 0;
                variants.emplace_back(v.name, resolve_fields(v.fields, bytes));
                if (bytes > largest) largest = bytes;
            }
            size = largest + 4;
        }
        Type* t = new_type(decl.structure ? TypeKind::Struct : TypeKind::Enum, shown, cname, size);
        t->fields = std::move(fields);
        t->variants = std::move(variants);
        for (const auto& field : t->fields) t->owns = t->owns || field.second->owns;
        for (const auto& v : t->variants)
            for (const auto& field : v.second) t->owns = t->owns || field.second->owns;
        for (const auto& field : t->fields) t->unique = t->unique || field.second->unique;
        for (const auto& v : t->variants)
            for (const auto& field : v.second) t->unique = t->unique || field.second->unique;
        // Copied freely if everything it owns is copied freely (strings, not lists).
        t->copies = t->owns;
        for (const auto& field : t->fields)
            t->copies = t->copies && (!field.second->owns || field.second->copies);
        for (const auto& v : t->variants)
            for (const auto& field : v.second)
                t->copies = t->copies && (!field.second->owns || field.second->copies);
        prog_.aggregates.push_back(t);
        return t;
    }

    // ---- generics ----

    void check_type_params(const std::vector<std::string>& params) {
        for (const auto& p : params)
            if (reserved(p)) fail({1, 1, mod_}, "'" + p + "' cannot be a type parameter");
    }

    // Stops a generic that keeps asking for ever larger versions of itself.
    void limit_instances(Loc loc) const {
        if (instance_count_ >= 500 || instance_depth_ >= 32)
            fail(loc, "too many generic instantiations");
    }

    static Binds bind(const std::vector<std::string>& params, const TypeArgs& args) {
        Binds binds;
        for (std::size_t i = 0; i < params.size(); ++i) binds[params[i]] = args[i];
        return binds;
    }

    static std::string angle(const TypeArgs& args) {
        std::string text = "<";
        for (std::size_t i = 0; i < args.size(); ++i) text += (i ? ", " : "") + args[i]->name;
        return text + ">";
    }

    // ---- traits ----

    TraitDecl* find_trait(const std::string& name, int module_index, Loc loc) {
        const int saved = mod_;
        mod_ = module_index;
        const auto dot = name.find('.');
        Key key{mod_, name};
        if (dot != std::string::npos) key = {imported(name.substr(0, dot)), name.substr(dot + 1)};
        mod_ = saved;
        auto it = traits_.find(key);
        if (it == traits_.end()) fail(loc, "unknown trait '" + name + "'");
        return it->second;
    }

    void promise(const Bounds& bounds, const TypeArgs& args, int module_index, Loc loc) {
        for (std::size_t i = 0; i < bounds.size(); ++i)
            for (const std::string& trait : bounds[i])
                promises_.push_back({args[i], trait, module_index, loc});
    }

    // Bounds of generics that are never used must still name real traits.
    void check_bound_names() {
        for (auto& [key, decl] : types_)
            if (decl.generic())
                for (const auto& list : decl.bounds())
                    for (const auto& t : list) find_trait(t, decl.module, {1, 1, key.first});
        for (auto& [key, decl] : functions_)
            for (const auto& list : decl.function->bounds)
                for (const auto& t : list) find_trait(t, decl.module, decl.function->loc);
    }

    // A type satisfies a trait if it has every method with the same signature.
    void check_promises() {
        for (std::size_t n = 0; n < promises_.size(); ++n) {
            const Promise p = promises_[n];  // the vector may grow
            TraitDecl& trait = *find_trait(p.trait, p.module, p.loc);
            const std::string start = p.type->name + " does not satisfy " + p.trait + ": ";
            for (const Function& wanted : trait.methods) {
                auto found = methods_.find({p.type, wanted.name});
                if (found == methods_.end())
                    fail(p.loc, start + "it has no method '" + wanted.name + "'");
                const Function& has = *found->second;
                const Binds self{{"Self", p.type}};
                int owner = p.module;
                for (const auto& [key, decl] : traits_)
                    if (decl == &trait) owner = key.first;
                bool same = has.params.size() == wanted.params.size() + 1;
                for (std::size_t i = 0; same && i < wanted.params.size(); ++i) {
                    const Param& a = wanted.params[i];
                    const Param& b = has.params[i + 1];
                    same = a.inout == b.inout && a.take == b.take &&
                           resolve_in(owner, self, *a.annotation) == b.type;
                }
                if (same)
                    same = has.result == (wanted.result_annotation
                                              ? resolve_in(owner, self, *wanted.result_annotation)
                                              : void_);
                if (!same) fail(p.loc, start + "method '" + wanted.name + "' has another signature");
            }
        }
        promises_.clear();
    }

    Function* keep(std::unique_ptr<Function> f) {
        prog_.instances.push_back(std::move(f));
        return prog_.instances.back().get();
    }

    void finish_methods() {
        if (finishing_) return;
        finishing_ = true;
        const int saved = mod_;
        Binds outer = binds_;
        bool any = false;
        for (std::size_t i = 0; i < pending_methods_.size(); ++i) {
            const Job job = pending_methods_[i];  // the vector may grow
            mod_ = job.module;
            binds_ = job.binds;
            signature(*job.function, job.self);
            methods_[{job.self, job.function->name}] = job.function;
            jobs_.push_back(job);
            any = true;
        }
        pending_methods_.clear();
        mod_ = saved;
        binds_ = outer;
        finishing_ = false;
        if (any) infer_self();
    }

    Function* instantiate_function(const FunctionDecl& decl, const TypeArgs& args, Loc loc) {
        const Function& generic = *decl.function;
        auto key = std::make_pair(&generic, args);
        auto found = function_instances_.find(key);
        if (found != function_instances_.end()) return found->second;
        limit_instances(loc);
        promise(generic.bounds, args, decl.module, loc);
        if (ready_) check_promises();  // report the bound before errors in the body
        Function* copy = keep(clone(generic));
        function_instances_[key] = copy;
        copy->cname = "fg" + std::to_string(++instance_count_) + "_" + copy->name;
        copy->type_params.clear();
        const int saved = mod_;
        Binds outer = binds_;
        mod_ = decl.module;
        binds_ = bind(generic.type_params, args);
        signature(*copy, nullptr);
        jobs_.push_back({copy, nullptr, mod_, binds_, generic.name + angle(args)});
        mod_ = saved;
        binds_ = outer;
        return copy;
    }

    // Bodies of generic instances. Checking one may create more.
    void instance_bodies() {
        for (std::size_t i = 0; i < jobs_.size(); ++i) {
            const Job job = jobs_[i];
            mod_ = job.module;
            binds_ = job.binds;
            context_ = " (while checking " + job.shown + ")";
            guarded(*job.function);
            context_.clear();
        }
        binds_.clear();
    }

    // Learns type parameters by matching a written type against an actual one.
    void unify(const TypeExpr& written, const Type* actual, const std::vector<std::string>& params,
               Binds& binds) {
        if (written.function) {
            if (actual->kind != TypeKind::Function || actual->params.size() != written.args.size())
                return;
            for (std::size_t i = 0; i < written.args.size(); ++i)
                unify(*written.args[i], actual->params[i], params, binds);
            if (written.result) unify(*written.result, actual->elem, params, binds);
            return;
        }
        if (written.elem) {
            if (actual->kind == TypeKind::Array)
                unify(*written.elem, actual->elem, params, binds);
            return;
        }
        for (const auto& p : params)
            if (p == written.name) {
                binds.emplace(p, actual);
                return;
            }
        if (written.name == "List" || written.name == "Ptr") {
            const TypeKind kind = written.name == "Ptr" ? TypeKind::Pointer : TypeKind::List;
            if (actual->kind == kind && written.args.size() == 1)
                unify(*written.args[0], actual->elem, params, binds);
            return;
        }
        auto origin = origins_.find(actual);
        if (origin == origins_.end() || origin->second.args.size() != written.args.size()) return;
        for (std::size_t i = 0; i < written.args.size(); ++i)
            unify(*written.args[i], origin->second.args[i], params, binds);
    }

    static bool known(const TypeExpr& t, const std::vector<std::string>& params,
                      const Binds& binds) {
        if (t.elem) return known(*t.elem, params, binds);
        if (t.result && !known(*t.result, params, binds)) return false;
        for (const auto& p : params)
            if (p == t.name) return binds.count(p) != 0;
        for (const auto& a : t.args)
            if (!known(*a, params, binds)) return false;
        return true;
    }

    // Resolves a type as written in the generic declaration of module `owner`.
    const Type* resolve_in(int owner, const Binds& binds, const TypeExpr& t) {
        const int saved = mod_;
        Binds outer = binds_;
        mod_ = owner;
        binds_ = binds;
        const Type* type = resolve(t);
        mod_ = saved;
        binds_ = outer;
        return type;
    }

    // Checks every argument exactly once and works out the type arguments.
    // Literals go last, so that in max(1, x) the type comes from x.
    TypeArgs deduce(Loc loc, const std::string& what, const std::vector<std::string>& params,
                    int owner, const std::vector<Slot>& slots, Binds binds) {
        for (bool literals : {false, true}) {
            for (const Slot& s : slots) {
                const bool literal = untyped(*s.arg) || s.arg->kind == ExprKind::Float;
                if (literal != literals) continue;
                if (known(*s.type, params, binds)) {
                    value_of(*s.arg, resolve_in(owner, binds, *s.type));
                } else {
                    unify(*s.type, value_of(*s.arg, nullptr), params, binds);
                }
            }
        }
        TypeArgs args;
        for (const auto& p : params) {
            auto it = binds.find(p);
            if (it == binds.end())
                fail(loc, "cannot infer type parameter '" + p + "' of '" + what +
                              "': write the type, as in x: Name<int> = ...");
            args.push_back(it->second);
        }
        for (const Slot& s : slots) {
            const Type* wanted = resolve_in(owner, binds, *s.type);
            if (s.arg->type != wanted)
                fail(s.arg->loc, "expected " + wanted->name + ", found " + s.arg->type->name);
        }
        return args;
    }

    const Type* generic_call(Expr& e, const FunctionDecl& decl, const Type* expected) {
        const Function& generic = *decl.function;
        positional(e);
        if (e.args.size() != generic.params.size())
            fail(e.loc, "'" + e.text + "' takes " + std::to_string(generic.params.size()) +
                            " argument(s), got " + std::to_string(e.args.size()));
        std::vector<Slot> slots;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Param& p = generic.params[i];
            if (p.inout != static_cast<bool>(e.arg_inout[i]))
                fail(e.args[i]->loc, p.inout
                                         ? "write 'inout' before this argument: it will be modified"
                                         : "'inout' is not expected here");
            slots.push_back({e.args[i].get(), p.annotation.get(), nullptr});
        }
        Binds binds;
        if (expected && generic.result_annotation)
            unify(*generic.result_annotation, expected, generic.type_params, binds);
        TypeArgs args = deduce(e.loc, e.text, generic.type_params, decl.module, slots, binds);
        const Function* instance = instantiate_function(decl, args, e.loc);
        for (std::size_t i = 0; i < e.args.size(); ++i) take_marker(e, i, generic.params[i]);
        std::set<std::string> borrowed;
        for (std::size_t i = 0; i < e.args.size(); ++i)
            if (e.arg_inout[i]) borrow_exclusively(*e.args[i], borrowed);
        e.callee = Callee::Function;
        e.cname = instance->cname;
        return instance->result;
    }

    // The instance of `decl` that the surrounding code asks for, or null.
    const Type* expected_instance(const TypeDecl& decl, const Type* expected) const {
        auto origin = origins_.find(expected);
        return origin != origins_.end() && origin->second.decl == &decl ? expected : nullptr;
    }

    // Name(field = value) for a generic struct.
    const Type* generic_construct(Expr& e, TypeDecl& decl, const Type* expected) {
        if (const Type* type = expected_instance(decl, expected)) return construct(e, type);
        if (!decl.structure) fail(e.loc, "write " + e.text + ".Variant(...)");
        by_value(e);
        std::vector<Slot> slots = named_slots(e, e.text, decl.structure->fields);
        TypeArgs args = deduce(e.loc, e.text, decl.type_params(), decl.module, slots, {});
        e.callee = Callee::Struct;
        return instantiate_type(decl, e.text, args, e.loc);
    }

    std::vector<Slot> named_slots(Expr& e, const std::string& owner,
                                  const std::vector<Param>& fields) {
        std::vector<Slot> slots;
        std::set<std::string> given;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const std::string& label = e.arg_names[i];
            if (label.empty())
                fail(e.args[i]->loc, "fields must be named: " + owner + "(field = value)");
            const TypeExpr* type = nullptr;
            for (const Param& f : fields)
                if (f.name == label) type = f.annotation.get();
            if (!type) fail(e.args[i]->loc, owner + " has no field '" + label + "'");
            if (!given.insert(label).second)
                fail(e.args[i]->loc, "field '" + label + "' given twice");
            slots.push_back({e.args[i].get(), type, &label});
        }
        for (const Param& f : fields)
            if (!given.count(f.name)) fail(e.loc, "missing field '" + f.name + "'");
        return slots;
    }

    // Enum.Variant(...) for a generic enum.
    const Type* generic_variant(Expr& e, TypeDecl& decl, const std::string& name,
                                const Type* expected) {
        if (const Type* type = expected_instance(decl, expected)) return variant(e, type);
        const Variant* found = nullptr;
        for (std::size_t i = 0; i < decl.enumeration->variants.size(); ++i)
            if (decl.enumeration->variants[i].name == e.text) {
                found = &decl.enumeration->variants[i];
                e.tag = static_cast<int>(i);
            }
        if (!found) fail(e.loc, name + " has no variant '" + e.text + "'");
        by_value(e);
        if (found->fields.empty())
            fail(e.loc, "write " + e.text + " without parentheses, it has no fields");
        std::vector<Slot> slots;
        if (!e.arg_names.empty() && !e.arg_names[0].empty()) {
            slots = named_slots(e, e.text, found->fields);
        } else {
            positional(e);
            if (e.args.size() != found->fields.size())
                fail(e.loc, "'" + e.text + "' has " + std::to_string(found->fields.size()) +
                                " field(s)");
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                slots.push_back({e.args[i].get(), found->fields[i].annotation.get(), nullptr});
                e.arg_names[i] = found->fields[i].name;
            }
        }
        TypeArgs args = deduce(e.loc, name, decl.type_params(), decl.module, slots, {});
        e.callee = Callee::Variant;
        return instantiate_type(decl, name, args, e.loc);
    }

    // ---- functions ----

    void signature(Function& f, const Type* self) {
        std::set<std::string> seen;
        for (auto& p : f.params) {
            if (p.name != "self") check_local_name(p.name, p.loc);
            if (!seen.insert(p.name).second) fail(p.loc, "duplicate parameter '" + p.name + "'");
            p.type = p.annotation ? resolve(*p.annotation) : self;
        }
        f.result = f.result_annotation ? resolve(*f.result_annotation) : void_;
    }

    void signatures(int m) {
        mod_ = m;
        for (auto& f : module().functions) {
            const bool entry = m == 0 && f.name == "main";
            if (!f.type_params.empty()) {
                if (entry) fail(f.loc, "'main' cannot be generic");
                continue;
            }
            signature(f, nullptr);
            if (entry && (!f.params.empty() || f.result != void_))
                fail(f.loc, "'main' takes no parameters and returns nothing");
        }
        for (auto& e : module().externs) {
            Function& f = e.function;
            signature(f, nullptr);
            for (auto& p : f.params)
                if (p.type->kind == TypeKind::Function) {
                    if (!p.type->params.empty() || p.type->elem != void_)
                        fail(p.loc, "only function() can be passed to C");
                } else if (p.type->is_aggregate()) {
                    fail(p.loc, "arrays, structs and enums cannot be passed to C yet");
                }
            if (f.result->is_aggregate() || f.result == str_)
                fail(f.loc, "a C function can only return a number, bool or nothing");
        }
        for (auto& s : module().structs) {
            if (!s.type_params.empty()) continue;
            const Type* self = types_.at({m, s.name}).type;
            std::set<std::string> seen;
            for (auto& field : s.fields) seen.insert(field.name);
            for (auto& f : s.methods) {
                if (!seen.insert(f.name).second)
                    fail(f.loc, "name '" + f.name + "' is already used in " + self->name);
                signature(f, self);
                f.cname = "mth" + std::to_string(++method_count_) + "_" + f.name;
                methods_[{self, f.name}] = &f;
            }
        }
    }

    // ---- implicit self ----

    // The type of self, self.a, self.a[i].b and so on; null for anything else.
    static const Type* self_path(const Expr& e, const Type* self) {
        if (e.kind == ExprKind::Name) return e.text == "self" ? self : nullptr;
        if (e.kind != ExprKind::Field && e.kind != ExprKind::Index) return nullptr;
        const Type* base = self_path(*e.args[0], self);
        if (!base) return nullptr;
        if (e.kind == ExprKind::Index) return base->elem;
        for (const auto& [name, type] : base->fields)
            if (name == e.text) return type;
        return nullptr;
    }

    bool mutates(const Expr* e, const Type* self) const {
        if (!e) return false;
        if (e->receiver) {
            if (const Type* t = self_path(*e->receiver, self)) {
                if (t->kind == TypeKind::List && (e->text == "push" || e->text == "pop"))
                    return true;
                auto m = methods_.find({t, e->text});
                if (m != methods_.end() && m->second->params[0].inout) return true;
            }
            if (mutates(e->receiver.get(), self)) return true;
        }
        if (e->kind == ExprKind::Call && !e->receiver && e->text == "address_of" &&
            e->args.size() == 1 && self_path(*e->args[0], self))
            return true;
        for (std::size_t i = 0; i < e->args.size(); ++i) {
            if (i < e->arg_inout.size() && e->arg_inout[i] && self_path(*e->args[i], self))
                return true;
            if (mutates(e->args[i].get(), self)) return true;
        }
        return false;
    }

    bool mutates(const Block& block, const Type* self) const {
        for (const auto& s : block) {
            if (s->kind == StmtKind::Assign && self_path(*s->target, self)) return true;
            for (const Expr* e : {s->target.get(), s->value.get(), s->end.get()})
                if (mutates(e, self)) return true;
            if (mutates(s->body, self) || mutates(s->orelse, self)) return true;
            for (const Arm& a : s->arms)
                if (mutates(a.body, self)) return true;
        }
        return false;
    }

    // A method without a written self modifies it only if its body does. Repeats
    // until nothing changes, because methods may call one another.
    void infer_self() {
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& [key, method] : methods_) {
                Param& self = method->params[0];
                if (self.infer && !self.inout && mutates(method->body, key.first))
                    self.inout = changed = true;
            }
        }
    }

    void check_top() {
        // Static globals become visible to top-level code at their declaration.
        std::set<std::string> pending;
        for (auto& s : module().top)
            if (s->is_static) pending.insert(s->name);
        scopes_.assign(1, {});
        for (auto& s : module().top) {
            if (s->is_static) {
                pending.erase(s->name);
                scopes_[0][s->name] = globals_.at({0, s->name});
            } else {
                pending_ = &pending;
                guarded(*s);
                pending_ = nullptr;
            }
        }
        scopes_.clear();
    }

    void function(Function& f) {
        current_ = &f;
        scopes_.assign(1, {});
        for (auto& p : f.params) {
            Symbol sym;
            sym.type = p.type;
            sym.cname = p.inout ? "(*v_" + p.name + ")" : "v_" + p.name;
            sym.is_param = true;
            sym.is_inout = p.inout;
            sym.is_take = p.take;
            scopes_[0][p.name] = sym;
        }
        scopes_.emplace_back();
        broken_.clear();
        for (auto& s : f.body) guarded(*s);
        scopes_.clear();
        current_ = nullptr;
        if (f.result != void_ && !always_returns(f.body))
            fail(f.loc, "function '" + f.name + "' does not return a value on every path");
    }

    void bodies(int m) {
        mod_ = m;
        for (auto& f : module().functions)
            if (f.type_params.empty()) guarded(f);
        for (auto& s : module().structs)
            if (s.type_params.empty())
                for (auto& f : s.methods) guarded(f);
    }

    // ---- statements ----

    void block(Block& body) {
        scopes_.emplace_back();
        for (auto& s : body) guarded(*s);
        scopes_.pop_back();
    }

    using Scopes = std::vector<std::map<std::string, Symbol>>;

    // A function without a name, while its body is being checked.
    struct Closure {
        Scopes outer;               // what surrounds it
        std::vector<Param> params;  // one for each variable it captures
        std::vector<ExprPtr> values;  // what to copy into them
    };

    static const Symbol* find_in(const Scopes& scopes, const std::string& name) {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end()) return &found->second;
        }
        return nullptr;
    }

    // The variable `name` from around closure number `level`, which keeps a copy.
    const Symbol* capture(std::size_t level, const std::string& name, Loc loc) {
        Closure& closure = *closures_[level];
        const Symbol* found = find_in(closure.outer, name);
        if (!found && level > 0) found = capture(level - 1, name, loc);
        if (!found) return nullptr;
        const Type* type = found->type;
        if (holds_pointer(type)) fail(loc, "a closure cannot keep a pointer");
        if (type->owns && !type->copies)
            fail(loc, "a closure keeps a copy of what it uses, and " + type->name +
                          " is not copied silently: make '" + name + "' a parameter");
        ExprPtr value = std::make_unique<Expr>();
        value->kind = ExprKind::Name;
        value->loc = loc;
        value->text = name;
        value->cname = found->cname;
        value->type = type;
        Symbol inside;
        inside.type = type;
        inside.cname = "v_" + name;
        inside.readonly = "it was captured by a closure, which has its own copy";
        inside.is_param = true;
        Param param;
        param.loc = loc;
        param.name = name;
        param.type = type;
        closure.values.push_back(std::move(value));
        closure.params.push_back(std::move(param));
        Scopes& mine = level + 1 < closures_.size() ? closures_[level + 1]->outer : scopes_;
        return &(mine[0][name] = inside);
    }

    const Type* lambda(Expr& e) {
        if (!e.lambda) return e.type;
        std::shared_ptr<Function> f = std::move(e.lambda);
        f->name = "function";
        f->cname = "dust_lambda_" + std::to_string(++lambdas_);
        std::vector<const Type*> types;
        std::map<std::string, Symbol> params;
        for (Param& p : f->params) {
            if (p.inout || p.take) fail(p.loc, "a closure has no 'inout' or 'take' parameters");
            p.type = resolve(*p.annotation);
            types.push_back(p.type);
            check_local_name(p.name, p.loc);
            Symbol sym;
            sym.type = p.type;
            sym.cname = "v_" + p.name;
            sym.is_param = true;
            if (!params.emplace(p.name, sym).second)
                fail(p.loc, "name '" + p.name + "' is already declared");
        }
        f->result = f->result_annotation ? resolve(*f->result_annotation) : void_;

        Closure closure;
        closure.outer = std::move(scopes_);
        closures_.push_back(&closure);
        Function* const around = current_;
        current_ = f.get();
        scopes_.assign(1, std::move(params));
        scopes_.emplace_back();
        const auto leave = [&] {
            scopes_ = std::move(closure.outer);
            closures_.pop_back();
            current_ = around;
        };
        try {
            statement(*f->body[0]);
        } catch (CompileError&) {
            leave();
            throw;
        }
        leave();

        // Captured variables come first, as ordinary parameters of the function.
        std::vector<Param> all = std::move(closure.params);
        for (Param& p : f->params) all.push_back(std::move(p));
        f->params = std::move(all);
        e.args = std::move(closure.values);
        e.cname = f->cname;
        auto kept = std::make_unique<Function>(std::move(*f));
        const Type* result = kept->result;
        prog_.instances.push_back(std::move(kept));
        return function_type(types, result);
    }

    const Symbol* lookup(const std::string& name, Loc loc) {
        if (const Symbol* local = find_in(scopes_, name)) return local;
        if (!closures_.empty())
            if (const Symbol* kept = capture(closures_.size() - 1, name, loc)) return kept;
        if (pending_ && pending_->count(name))
            fail(loc, "'" + name + "' is used before it is declared");
        auto found = globals_.find({mod_, name});
        return found == globals_.end() ? nullptr : &found->second;
    }

    std::string declare(const std::string& name, const Type* type, const char* readonly, Loc loc) {
        check_local_name(name, loc);
        if (scopes_.back().count(name)) fail(loc, "name '" + name + "' is already declared");
        Symbol sym;
        sym.type = type;
        sym.cname = "v_" + name;
        sym.readonly = readonly;
        scopes_.back()[name] = sym;
        return sym.cname;
    }

    void declare(Stmt& s, const std::string& name, const Type* type, const char* readonly) {
        s.cname = declare(name, type, readonly, s.loc);
        s.declares = true;
        s.type = type;
    }

    void statement(Stmt& s) {
        switch (s.kind) {
            case StmtKind::Expr:
                if (s.value->kind != ExprKind::Call)
                    fail(s.loc, "this expression has no effect");
                if (s.value->spawn)
                    fail(s.loc, "keep the Task in a variable, or the thread is waited for at once");
                expr(*s.value, nullptr);
                break;
            case StmtKind::Constant: {
                const Type* declared = s.annotation ? resolve(*s.annotation) : nullptr;
                const Type* type = value_of(*s.value, declared);
                declare(s, s.name, type, "it is a constant");
                break;
            }
            case StmtKind::Assign:
                assign(s);
                break;
            case StmtKind::If:
                value_of(*s.value, bool_);
                block(s.body);
                block(s.orelse);
                break;
            case StmtKind::While:
                value_of(*s.value, bool_);
                ++loop_depth_;
                block(s.body);
                --loop_depth_;
                break;
            case StmtKind::For:
                for_loop(s);
                break;
            case StmtKind::Return:
                if (!current_) fail(s.loc, "'return' outside a function");
                if (current_->result == void_) {
                    if (s.value) fail(s.loc, "this function does not return a value");
                } else {
                    if (!s.value) fail(s.loc, "missing return value");
                    value_of(*s.value, current_->result);
                }
                break;
            case StmtKind::Break:
            case StmtKind::Continue:
                if (loop_depth_ == 0) fail(s.loc, "'break' and 'continue' only work in a loop");
                break;
            case StmtKind::Pass:
                break;
            case StmtKind::Match:
                match(s);
                break;
            case StmtKind::Unsafe:
                // Not a new scope: results of unsafe calls stay usable afterwards.
                ++unsafe_depth_;
                for (auto& inner : s.body) guarded(*inner);
                --unsafe_depth_;
                break;
        }
    }

    void match(Stmt& s) {
        const Type* type = value_of(*s.value, nullptr);
        if (type->kind != TypeKind::Enum && !type->is_int())
            fail(s.value->loc, "match works on enums and integers, not " + type->name);
        if (s.arms.empty()) fail(s.loc, "match needs at least one case");
        std::set<int> tags;
        std::set<std::pair<std::uint64_t, bool>> numbers;
        bool wildcard = false;
        for (Arm& a : s.arms) {
            if (wildcard) fail(a.loc, "this case can never be reached");
            scopes_.emplace_back();
            if (a.wildcard) {
                wildcard = true;
                if (type->kind == TypeKind::Enum && tags.size() == type->variants.size())
                    fail(a.loc, "this case can never be reached");
            } else if (type->is_int()) {
                if (!a.variant.empty()) fail(a.loc, "expected an integer pattern");
                Expr literal;
                literal.loc = a.loc;
                literal.value = a.value;
                if (a.negative && !type->is_signed)
                    fail(a.loc, type->name + " cannot be negative");
                check_range(literal, type, a.negative);
                if (!numbers.insert({a.value, a.negative && a.value != 0}).second)
                    fail(a.loc, "this value is already handled");
            } else {
                const std::string full = type->name.substr(0, type->name.find('<'));
                bool qualified_ok = a.qualifier.empty() || full == a.qualifier ||
                                    full.substr(full.find('.') + 1) == a.qualifier;
                a.tag = -1;
                for (std::size_t i = 0; i < type->variants.size(); ++i)
                    if (type->variants[i].first == a.variant) a.tag = static_cast<int>(i);
                if (a.tag < 0 || !qualified_ok)
                    fail(a.loc, type->name + " has no variant '" + a.variant + "'");
                if (!tags.insert(a.tag).second)
                    fail(a.loc, "variant '" + a.variant + "' is already handled");
                a.fields = type->variants[static_cast<std::size_t>(a.tag)].second;
                if (a.bindings.size() != a.fields.size())
                    fail(a.loc, "variant '" + a.variant + "' has " +
                                    std::to_string(a.fields.size()) + " field(s)");
                for (std::size_t i = 0; i < a.bindings.size(); ++i)
                    if (a.bindings[i] != "_")
                        declare(a.bindings[i], a.fields[i].second, "it is bound by 'case'", a.loc);
            }
            block(a.body);
            scopes_.pop_back();
        }
        if (wildcard) return;
        if (type->is_int()) fail(s.loc, "match on an integer needs 'case _'");
        for (std::size_t i = 0; i < type->variants.size(); ++i)
            if (!tags.count(static_cast<int>(i)))
                fail(s.loc, "match does not handle '" + type->variants[i].first + "'");
    }

    // for x in list: x is each element in turn, to read. The borrow checker keeps
    // the list unchanged while the loop goes through it.
    void for_each(Stmt& s) {
        const Type* of = value_of(*s.value, nullptr);
        if (of->kind != TypeKind::List && of->kind != TypeKind::Array)
            fail(s.value->loc, "'for' needs a range (a..b), a list or an array, found " + of->name);
        scopes_.emplace_back();
        declare(s, s.name, of->elem, "it is the element of a 'for' loop");
        ++loop_depth_;
        block(s.body);
        --loop_depth_;
        scopes_.pop_back();
    }

    void for_loop(Stmt& s) {
        if (!s.end) return for_each(s);
        const Type* type = nullptr;
        if (untyped(*s.value)) {
            type = value_of(*s.end, nullptr);
            value_of(*s.value, type);
        } else {
            type = value_of(*s.value, nullptr);
            value_of(*s.end, type);
        }
        if (!type->is_int()) fail(s.value->loc, "range bounds must be integers");
        scopes_.emplace_back();
        declare(s, s.name, type, "it is a loop variable");
        ++loop_depth_;
        block(s.body);
        --loop_depth_;
        scopes_.pop_back();
    }

    void assign(Stmt& s) {
        Expr& target = *s.target;
        if (target.kind == ExprKind::Name && target.text != "self") {
            const Symbol* sym = lookup(target.text, target.loc);
            // An annotation always declares; a plain "=" declares only unknown names.
            if (s.annotation || !sym) {
                if (s.op != "=") fail(target.loc, "undefined name '" + target.text + "'");
                const Type* declared = s.annotation ? resolve(*s.annotation) : nullptr;
                const Type* type = value_of(*s.value, declared);
                declare(s, target.text, type, nullptr);
                target.type = type;
                target.cname = s.cname;
                return;
            }
        } else if (s.annotation) {
            fail(target.loc, "only a variable can have a type annotation");
        }
        check_writable(target);
        const Type* type = expr(target, nullptr);
        if (s.op == "=") {
            value_of(*s.value, type);
        } else {
            std::string op = s.op.substr(0, s.op.size() - 1);
            bool shift = op == "<<" || op == ">>";
            bool bitwise = shift || op == "&" || op == "|" || op == "^";
            if (!(op == "+" && type == str_) &&
                (!type->is_number() || ((bitwise || op == "%") && !type->is_int())))
                fail(s.loc, "operator '" + s.op + "' does not work on " + type->name);
            const Type* rhs = value_of(*s.value, shift && !untyped(*s.value) ? nullptr : type);
            if (shift && !rhs->is_int()) fail(s.value->loc, "shift amount must be an integer");
        }
        s.type = type;
    }

    // The variable an assignable expression belongs to.
    const Expr& check_writable(const Expr& target) {
        const Expr* root = &target;
        while (root->kind == ExprKind::Index || root->kind == ExprKind::Field) {
            const Expr& base = *root->args[0];
            if (root->kind == ExprKind::Field && base.kind == ExprKind::Name &&
                imported(base.text) >= 0)
                fail(target.loc, "another module's names are read-only");
            root = &base;
        }
        if (root->kind != ExprKind::Name) fail(target.loc, "cannot assign to this expression");
        if (root->foreign) fail(target.loc, "another module's names are read-only");
        const Symbol* sym = lookup(root->text, root->loc);
        if (!sym) fail(root->loc, "undefined name '" + root->text + "'");
        if (sym->readonly)
            fail(target.loc, "cannot assign to '" + root->text + "': " + sym->readonly);
        if (sym->is_param && !sym->is_inout && !sym->is_take &&
            (sym->type->is_aggregate() || sym->type == str_)) {
            if (root->text == "self")
                fail(target.loc, "cannot modify 'self', declare the method with 'inout self'");
            fail(target.loc, "cannot modify parameter '" + root->text +
                                 "': copy it first, or declare it 'inout'");
        }
        return *root;
    }

    // Something passed by reference: it must be writable, local, and not passed twice.
    void borrow_exclusively(const Expr& e, std::set<std::string>& borrowed) {
        const Expr& root = check_writable(e);
        const Symbol* sym = lookup(root.text, root.loc);
        if (sym->is_global) fail(e.loc, "a global cannot be passed as 'inout'");
        if (!borrowed.insert(sym->cname).second)
            fail(e.loc, "'" + root.text + "' is already passed as 'inout' in this call");
    }

    // ---- expressions ----

    // An expression that must produce a value, of type `expected` if given.
    const Type* value_of(Expr& e, const Type* expected) {
        const Type* type = expr(e, expected);
        if (type == void_) fail(e.loc, "this call returns nothing");
        if (expected && type != expected)
            fail(e.loc, "expected " + expected->name + ", found " + type->name);
        return type;
    }

    const Type* expr(Expr& e, const Type* expected) {
        e.type = infer(e, expected);
        return e.type;
    }

    void check_range(const Expr& e, const Type* type, bool negative) const {
        std::uint64_t max = 0;
        if (type->is_signed) {
            max = (1ull << (type->bits - 1)) - (negative ? 0 : 1);
        } else {
            max = type->bits == 64 ? UINT64_MAX : (1ull << type->bits) - 1;
        }
        if (e.value > max) fail(e.loc, "number does not fit in " + type->name);
    }

    bool is_variable(const std::string& name, Loc loc) { return lookup(name, loc) != nullptr; }

    // The declaration of the type that `e` names (T or module.T), or null if e is a value.
    TypeDecl* decl_named(const Expr& e) {
        Key key;
        if (e.kind == ExprKind::Name && !is_variable(e.text, e.loc)) {
            key = {mod_, e.text};
        } else if (e.kind == ExprKind::Field && e.args[0]->kind == ExprKind::Name &&
                   imported(e.args[0]->text) >= 0) {
            key = {imported(e.args[0]->text), e.text};
        } else {
            return nullptr;
        }
        auto it = types_.find(key);
        return it == types_.end() ? nullptr : &it->second;
    }

    static int variant_tag(const Type* type, const std::string& name) {
        for (std::size_t i = 0; i < type->variants.size(); ++i)
            if (type->variants[i].first == name) return static_cast<int>(i);
        return -1;
    }

    // A literal, or something that takes its type the way a literal does.
    bool untyped(const Expr& e) {
        if (e.kind == ExprKind::Int) return true;
        if (e.kind == ExprKind::Unary && e.text != "not") return untyped(*e.args[0]);
        if (e.kind == ExprKind::Binary) return untyped(*e.args[0]) && untyped(*e.args[1]);
        if (e.kind == ExprKind::Name) {
            const Symbol* sym = lookup(e.text, e.loc);
            return sym && sym->adapts;
        }
        if (e.kind == ExprKind::Field && e.args[0]->kind == ExprKind::Name &&
            imported(e.args[0]->text) >= 0) {
            auto it = globals_.find({imported(e.args[0]->text), e.text});
            return it != globals_.end() && it->second.adapts;
        }
        return false;
    }

    // Replaces the name of an adapting constant by its value in the wanted type.
    const Type* adapt(Expr& e, const Symbol& sym, const Type* wanted) {
        const std::uint64_t top = wanted->is_signed
                                      ? (1ull << (wanted->bits - 1)) - (sym.negative ? 0 : 1)
                                  : wanted->bits == 64 ? UINT64_MAX
                                                       : (1ull << wanted->bits) - 1;
        if (sym.magnitude > top || (sym.negative && !wanted->is_signed && sym.magnitude != 0))
            fail(e.loc, "constant '" + e.text + "' does not fit in " + wanted->name);
        auto number = std::make_unique<Expr>();
        number->kind = ExprKind::Int;
        number->loc = e.loc;
        number->value = sym.magnitude;
        number->type = wanted;
        if (sym.negative) {
            e.kind = ExprKind::Unary;
            e.text = "-";
            e.args.clear();
            e.args.push_back(std::move(number));
        } else {
            e.kind = ExprKind::Int;
            e.value = sym.magnitude;
            e.args.clear();
        }
        return wanted;
    }

    const Type* infer(Expr& e, const Type* expected) {
        switch (e.kind) {
            case ExprKind::Int: {
                if (expected && expected->kind == TypeKind::Float) return expected;
                const Type* type = expected && expected->is_int() ? expected : int_;
                check_range(e, type, false);
                return type;
            }
            case ExprKind::Float:
                return expected && expected->kind == TypeKind::Float ? expected : float_;
            case ExprKind::String:
                return str_;
            case ExprKind::Bool:
                return bool_;
            case ExprKind::Name: {
                const Symbol* sym = lookup(e.text, e.loc);
                if (!sym) {
                    auto f = functions_.find({mod_, e.text});
                    if (f != functions_.end()) return function_value(e, f->second);
                    std::string hint = current_ ? " (top-level variables are visible in functions "
                                                  "only if their value is a literal)"
                                                : "";
                    fail(e.loc, "undefined name '" + e.text + "'" + hint);
                }
                if (sym->adapts && expected && expected->is_int() && expected != sym->type)
                    return adapt(e, *sym, expected);
                e.cname = sym->cname;
                return sym->type;
            }
            case ExprKind::Unary:
                return unary(e, expected);
            case ExprKind::Binary:
                return binary(e, expected);
            case ExprKind::Call:
                return call(e, expected);
            case ExprKind::Index: {
                const Type* base = value_of(*e.args[0], nullptr);
                if (base->kind != TypeKind::Array && base->kind != TypeKind::List)
                    fail(e.loc, "cannot index a value of type " + base->name);
                Expr& index = *e.args[1];
                const Type* it = value_of(index, nullptr);
                if (!it->is_int()) fail(index.loc, "array index must be an integer");
                if (base->kind == TypeKind::Array && index.kind == ExprKind::Int &&
                    index.value >= base->length)
                    fail(index.loc, "index is out of bounds for " + base->name);
                return base->elem;
            }
            case ExprKind::Field:
                return field(e, expected);
            case ExprKind::Lambda:
                return lambda(e);
            case ExprKind::Array: {
                if (expected && expected->kind == TypeKind::List) {
                    for (auto& item : e.args) value_of(*item, expected->elem);
                    return expected;
                }
                const Type* elem =
                    expected && expected->kind == TypeKind::Array ? expected->elem : nullptr;
                if (e.args.empty()) fail(e.loc, "array length must be at least 1");
                for (auto& item : e.args) elem = value_of(*item, elem);
                return array_of(elem, e.args.size(), e.loc);
            }
            case ExprKind::Repeat: {
                const Type* elem =
                    expected && expected->kind == TypeKind::Array ? expected->elem : nullptr;
                elem = value_of(*e.args[0], elem);
                if (elem->owns && !elem->copies)
                    fail(e.loc, "cannot repeat a value that owns memory");
                return array_of(elem, array_length(*e.args[1]), e.args[1]->loc);
            }
        }
        fail(e.loc, "unsupported expression");
    }

    const Type* field(Expr& e, const Type* expected) {
        Expr& base_expr = *e.args[0];
        // module.name
        if (base_expr.kind == ExprKind::Name && imported(base_expr.text) >= 0) {
            auto it = globals_.find({imported(base_expr.text), e.text});
            if (it == globals_.end()) {
                auto f = functions_.find({imported(base_expr.text), e.text});
                if (f != functions_.end()) return function_value(e, f->second);
            }
            if (it == globals_.end())
                fail(e.loc, "module '" + base_expr.text + "' has no variable '" + e.text + "'");
            if (it->second.adapts && expected && expected->is_int() &&
                expected != it->second.type)
                return adapt(e, it->second, expected);
            // From here on it behaves as an ordinary variable.
            e.kind = ExprKind::Name;
            e.foreign = true;
            e.cname = it->second.cname;
            return it->second.type;
        }
        // Enum.Variant
        if (TypeDecl* decl = decl_named(base_expr); decl && decl->enumeration) {
            const Type* named = decl->generic()
                                    ? expected_instance(*decl, expected)
                                    : resolve_decl(*decl, base_expr.text, base_expr.loc);
            if (!named)
                fail(e.loc, "cannot infer the type arguments of '" + base_expr.text +
                                "': write the type, as in x: Name<int> = ...");
            e.tag = variant_tag(named, e.text);
            if (e.tag < 0) fail(e.loc, named->name + " has no variant '" + e.text + "'");
            if (!named->variants[static_cast<std::size_t>(e.tag)].second.empty())
                fail(e.loc, "variant '" + e.text + "' needs values: " + e.text + "(...)");
            e.variant = true;
            return named;
        }
        const Type* base = value_of(base_expr, nullptr);
        for (const auto& [name, type] : base->fields)
            if (name == e.text) return type;
        fail(e.loc, base->name + " has no field '" + e.text + "'");
    }

    const Type* unary(Expr& e, const Type* expected) {
        Expr& arg = *e.args[0];
        if (e.text == "not") return value_of(arg, bool_);
        const Type* want = expected && expected->is_number() ? expected : nullptr;
        if (e.text == "-" && arg.kind == ExprKind::Int &&
            !(want && want->kind == TypeKind::Float)) {
            const Type* type = want ? want : int_;
            if (!type->is_signed) fail(e.loc, type->name + " cannot be negative");
            check_range(arg, type, true);
            arg.type = type;
            return type;
        }
        const Type* type = value_of(arg, want);
        if (e.text == "~") {
            if (!type->is_int()) fail(e.loc, "'~' needs an integer");
        } else if (!type->is_number() || (type->is_int() && !type->is_signed)) {
            fail(e.loc, "cannot negate " + type->name);
        }
        return type;
    }

    const Type* binary(Expr& e, const Type* expected) {
        const std::string& op = e.text;
        Expr& left = *e.args[0];
        Expr& right = *e.args[1];
        if (op == "and" || op == "or") {
            value_of(left, bool_);
            value_of(right, bool_);
            return bool_;
        }
        bool compare = is_comparison(op);
        const Type* want = !compare && expected && expected->is_number() ? expected : nullptr;
        if (op == "<<" || op == ">>") {
            const Type* type = value_of(left, want);
            const Type* amount = value_of(right, nullptr);
            if (!type->is_int() || !amount->is_int()) fail(e.loc, "shifts need integers");
            return type;
        }
        // A bare literal takes its type from the other operand.
        const Type* type = nullptr;
        if (untyped(left) && !untyped(right)) {
            type = value_of(right, want);
            value_of(left, type);
        } else {
            type = value_of(left, want);
            value_of(right, type);
        }
        bool ok = false;
        if (op == "==" || op == "!=")
            ok = !type->is_aggregate() || type->kind == TypeKind::Function ||
                 (type->kind == TypeKind::Enum && !type->has_payload());
        else if (op == "+" && type == str_) ok = true;
        else if (compare || op == "+" || op == "-" || op == "*" || op == "/") ok = type->is_number();
        else ok = type->is_int();  // % & | ^
        if (!ok) fail(e.loc, "operator '" + op + "' does not work on " + type->name);
        return compare ? bool_ : type;
    }

    // ---- calls ----

    void positional(const Expr& e) const {
        for (const auto& label : e.arg_names)
            if (!label.empty()) fail(e.loc, "'" + e.text + "' does not take named arguments");
    }

    void by_value(const Expr& e) const {
        for (std::size_t i = 0; i < e.args.size(); ++i)
            if (e.arg_inout[i] || e.arg_take[i])
                fail(e.args[i]->loc, e.arg_take[i] ? "'take' is not expected here"
                                                   : "'inout' is not expected here");
    }

    // "take" is written when a variable is handed over; a fresh value needs no word.
    void take_marker(const Expr& call, std::size_t i, const Param& p) const {
        const Expr& a = *call.args[i];
        const bool written = call.arg_take[i];
        if (written && !p.take) fail(a.loc, "'take' is not expected here");
        const bool place = a.kind == ExprKind::Name || a.kind == ExprKind::Field ||
                           a.kind == ExprKind::Index;
        if (p.take && !written && place && a.type->owns && !a.type->copies)
            fail(a.loc, "write 'take' before this argument: the function will own it");
    }

    // Checks arguments against parameters, skipping `first` of them (self).
    void arguments(Expr& e, const Function& fn, std::size_t first,
                   std::set<std::string>& borrowed) {
        positional(e);
        const std::size_t count = fn.params.size() - first;
        if (e.args.size() != count)
            fail(e.loc, "'" + e.text + "' takes " + std::to_string(count) + " argument(s), got " +
                            std::to_string(e.args.size()));
        for (std::size_t i = 0; i < count; ++i) {
            const Param& p = fn.params[i + first];
            Expr& a = *e.args[i];
            if (p.inout != static_cast<bool>(e.arg_inout[i]))
                fail(a.loc, p.inout ? "write 'inout' before this argument: it will be modified"
                                    : "'inout' is not expected here");
            value_of(a, p.type);
            take_marker(e, i, p);
            if (p.inout) borrow_exclusively(a, borrowed);
        }
    }

    const Type* call_function(Expr& e, const FunctionDecl& decl) {
        if (decl.external && unsafe_depth_ == 0)
            fail(e.loc, "calling C function '" + e.text + "' is only allowed in 'unsafe:'");
        std::set<std::string> borrowed;
        arguments(e, *decl.function, 0, borrowed);
        e.callee = decl.external ? Callee::Extern : Callee::Function;
        e.cname = decl.function->cname;
        return decl.function->result;
    }

    const Type* call(Expr& e, const Type* expected) {
        if (!e.spawn) return plain_call(e, expected);
        const Type* wanted =
            expected && expected->kind == TypeKind::Task ? expected->elem : nullptr;
        const Type* result = plain_call(e, wanted);
        if (e.callee != Callee::Function || e.receiver)
            fail(e.loc, "spawn needs a call of a function written in dustinc, not a method");
        return task_of(result);
    }

    const Type* plain_call(Expr& e, const Type* expected) {
        if (e.receiver) return member_call(e, expected);
        if (e.text == "print") {
            positional(e);
            by_value(e);
            for (auto& a : e.args)
            {
                const Type* shown = value_of(*a, nullptr);
                if (shown->kind == TypeKind::Function)
                    fail(a->loc, "print cannot show a function");
                if (shown->is_aggregate())
                    fail(a->loc, "print cannot show arrays, structs or enums yet");
                if (shown->kind == TypeKind::Pointer)
                    fail(a->loc, "print the number instead: p.address()");
            }
            e.callee = Callee::Print;
            return void_;
        }
        // A variable that holds a function is called like one.
        if (const Symbol* sym = lookup(e.text, e.loc);
            sym && sym->type->kind == TypeKind::Function) {
            positional(e);
            by_value(e);
            const Type* type = sym->type;
            const std::string cname = sym->cname;
            if (e.args.size() != type->params.size())
                fail(e.loc, "'" + e.text + "' takes " + std::to_string(type->params.size()) +
                                " argument(s)");
            for (std::size_t i = 0; i < e.args.size(); ++i) value_of(*e.args[i], type->params[i]);
            e.callee = Callee::Indirect;
            e.cname = cname;
            return type->elem;
        }
        if (e.text == "asm" && !functions_.count({mod_, e.text})) {
            positional(e);
            by_value(e);
            need_unsafe(e, "asm");
            if (e.args.size() != 1 || e.args[0]->kind != ExprKind::String)
                fail(e.loc, "asm() takes one string literal");
            value_of(*e.args[0], str_);
            e.callee = Callee::Asm;
            return void_;
        }
        if (const Type* result = builtin_call(e)) return result;
        if (e.text == "address_of") {
            positional(e);
            by_value(e);
            need_unsafe(e, "address_of");
            if (e.args.size() != 1) fail(e.loc, "address_of takes one variable");
            Expr& of = *e.args[0];
            const Type* type = value_of(of, nullptr);
            if (of.kind != ExprKind::Name && of.kind != ExprKind::Field &&
                of.kind != ExprKind::Index)
                fail(of.loc, "address_of needs a variable, field or element");
            check_writable(of);
            e.callee = Callee::AddressOf;
            return pointer_to(type, e.loc);
        }
        if (e.text == "Ptr") {
            positional(e);
            by_value(e);
            need_unsafe(e, "Ptr");
            if (e.args.size() != 1) fail(e.loc, "Ptr() takes one address");
            if (!expected || expected->kind != TypeKind::Pointer)
                fail(e.loc, "write the type, as in p: Ptr<u32> = Ptr(address)");
            const Type* hint = e.args[0]->kind == ExprKind::Int ? named_.at("u64") : nullptr;
            const Type* from = value_of(*e.args[0], hint);
            if (!from->is_int()) fail(e.args[0]->loc, "an address is an integer");
            e.callee = Callee::Pointer;
            return expected;
        }
        if (e.text == "str" || e.text == "string") {
            positional(e);
            by_value(e);
            if (e.args.size() != 1) fail(e.loc, "str() takes one value");
            const Type* from = value_of(*e.args[0], nullptr);
            if (!from->is_number() && from != bool_ && from != str_)
                fail(e.loc, "cannot convert " + from->name + " to str");
            e.callee = Callee::Text;
            return str_;
        }
        if (e.text == "List") {
            if (!e.args.empty()) fail(e.loc, "List() takes no values, use [a, b, c]");
            if (!expected || expected->kind != TypeKind::List)
                fail(e.loc, "write the type, as in x: List<int> = List()");
            e.callee = Callee::ListNew;
            return expected;
        }
        if (e.text == "Channel") {
            if (!e.args.empty()) fail(e.loc, "Channel() takes no values");
            if (!expected || expected->kind != TypeKind::Channel)
                fail(e.loc, "write the type, as in c: Channel<int> = Channel()");
            e.callee = Callee::ChannelNew;
            return expected;
        }
        if (e.text == "len") {
            positional(e);
            by_value(e);
            const Type* of = e.args.size() == 1 ? value_of(*e.args[0], nullptr) : void_;
            if (of->kind != TypeKind::Array && of->kind != TypeKind::List && of != str_)
                fail(e.loc, "len takes one array, list or str");
            e.callee = Callee::Len;
            return int_;
        }
        // int(x), or T(x) where the type parameter T stands for a number.
        const Type* to = nullptr;
        if (auto bound = binds_.find(e.text); bound != binds_.end()) {
            to = bound->second;
            if (!to->is_number()) fail(e.loc, "cannot convert to " + to->name);
        } else if (auto builtin = named_.find(e.text);
                   builtin != named_.end() && builtin->second->is_number()) {
            to = builtin->second;
        }
        if (to) {
            positional(e);
            by_value(e);
            if (e.args.size() != 1) fail(e.loc, e.text + "() takes one value");
            // Convert a literal directly, so that u64(0xFFFFFFFFFFFFFFFF) works.
            const Type* hint = e.args[0]->kind == ExprKind::Int ? to : nullptr;
            const Type* from = value_of(*e.args[0], hint);
            if (!from->is_number() && from != bool_)
                fail(e.loc, "cannot convert " + from->name + " to " + to->name);
            e.callee = Callee::Convert;
            return to;
        }
        auto t = types_.find({mod_, e.text});
        if (t != types_.end()) return construct_named(e, t->second, expected);
        auto f = functions_.find({mod_, e.text});
        if (f == functions_.end()) fail(e.loc, "unknown function '" + e.text + "'");
        if (!f->second.function->type_params.empty()) return generic_call(e, f->second, expected);
        return call_function(e, f->second);
    }

    // receiver.name(...): a module member, an enum variant or a method.
    const Type* construct_named(Expr& e, TypeDecl& decl, const Type* expected) {
        if (decl.generic()) return generic_construct(e, decl, expected);
        return construct(e, resolve_decl(decl, e.text, e.loc));
    }

    const Type* member_call(Expr& e, const Type* expected) {
        Expr& receiver = *e.receiver;
        if (receiver.kind == ExprKind::Name && imported(receiver.text) >= 0) {
            const int m = imported(receiver.text);
            e.receiver.reset();
            auto t = types_.find({m, e.text});
            if (t != types_.end()) return construct_named(e, t->second, expected);
            auto f = functions_.find({m, e.text});
            if (f == functions_.end()) fail(e.loc, "the module has no function '" + e.text + "'");
            if (!f->second.function->type_params.empty())
                return generic_call(e, f->second, expected);
            return call_function(e, f->second);
        }
        if (TypeDecl* decl = decl_named(receiver)) {
            if (!decl->enumeration)
                fail(e.loc, "call methods on a value, not on the type " + receiver.text);
            if (decl->generic()) return generic_variant(e, *decl, receiver.text, expected);
            return variant(e, resolve_decl(*decl, receiver.text, receiver.loc));
        }
        const Type* type = value_of(receiver, nullptr);
        if (type == str_) return str_method(e);
        if (type->kind == TypeKind::Pointer) return pointer_call(e, type);
        if (type->kind == TypeKind::List && (e.text == "push" || e.text == "pop")) {
            positional(e);
            by_value(e);
            const std::size_t wanted = e.text == "push" ? 1 : 0;
            if (e.args.size() != wanted)
                fail(e.loc, "'" + e.text + "' takes " + std::to_string(wanted) + " argument(s)");
            if (wanted) value_of(*e.args[0], type->elem);
            std::set<std::string> borrowed;
            borrow_exclusively(receiver, borrowed);
            e.callee = wanted ? Callee::ListPush : Callee::ListPop;
            return wanted ? void_ : type->elem;
        }
        if (type->kind == TypeKind::Channel && e.text != "clone") {
            positional(e);
            if (e.text == "send") {
                by_value(e);
                if (e.args.size() != 1) fail(e.loc, "'send' takes 1 argument(s)");
                value_of(*e.args[0], type->elem);
                e.callee = Callee::Send;
                return void_;
            }
            if (e.text == "receive") {
                if (e.args.size() != 1 || !e.arg_inout[0])
                    fail(e.loc, "receive(inout x) puts the next value into x");
                value_of(*e.args[0], type->elem);
                std::set<std::string> borrowed;
                borrow_exclusively(*e.args[0], borrowed);
                e.callee = Callee::Receive;
                return bool_;
            }
            if (e.text != "close") fail(e.loc, "a Channel has send(), receive() and close()");
            by_value(e);
            if (!e.args.empty()) fail(e.loc, "'close' takes no arguments");
            e.callee = Callee::Close;
            return void_;
        }
        if (type->kind == TypeKind::Task) {
            if (e.text == "clone") fail(e.loc, "a Task cannot be copied");
            if (e.text != "join") fail(e.loc, "a Task has only join()");
            by_value(e);
            if (!e.args.empty()) fail(e.loc, "'join' takes no arguments");
            e.callee = Callee::Join;
            return type->elem;
        }
        if (e.text == "clone" && !methods_.count({type, e.text})) {
            if (type->unique) fail(e.loc, "a Task cannot be copied");
            by_value(e);
            if (!e.args.empty()) fail(e.loc, "'clone' takes no arguments");
            e.callee = Callee::Clone;
            return type;
        }
        auto method = methods_.find({type, e.text});
        if (method == methods_.end()) fail(e.loc, type->name + " has no method '" + e.text + "'");
        const Function& fn = *method->second;
        std::set<std::string> borrowed;
        e.self_inout = fn.params[0].inout;
        if (e.self_inout) borrow_exclusively(receiver, borrowed);
        arguments(e, fn, 1, borrowed);
        e.callee = Callee::Function;
        e.cname = fn.cname;
        return fn.result;
    }

    void expect_args(Expr& e, const std::vector<const Type*>& wanted) {
        positional(e);
        if (e.args.size() != wanted.size())
            fail(e.loc, "'" + e.text + "' takes " + std::to_string(wanted.size()) +
                            " argument(s)");
        for (std::size_t i = 0; i < wanted.size(); ++i) value_of(*e.args[i], wanted[i]);
    }

    // A built-in function, or null if `e` is not a call of one.
    const Type* builtin_call(Expr& e) {
        const std::string& name = e.text;
        if (functions_.count({mod_, name})) return nullptr;  // the program's own function wins
        const Type* byte = named_.at("u8");
        const Type* result = nullptr;
        if (name == "input") {
            by_value(e);
            if (e.args.size() > 1) fail(e.loc, "input() takes at most a prompt");
            if (!e.args.empty()) value_of(*e.args[0], str_);
            result = str_;
        } else if (name == "chr") {
            by_value(e);
            expect_args(e, {byte});
            result = str_;
        } else if (name == "hash") {
            by_value(e);
            positional(e);
            const Type* of = e.args.size() == 1 ? value_of(*e.args[0], nullptr) : void_;
            if (!of->is_int() && of != str_ && of != bool_)
                fail(e.loc, "hash() takes one integer, bool or str");
            result = named_.at("u64");
        } else if (name == "__net_receive" || name == "__net_send") {
            // Used by std.net, whose C half does the work.
            positional(e);
            if (e.args.size() != 2) fail(e.loc, "'" + name + "' takes 2 arguments");
            value_of(*e.args[0], int_);
            if (name == "__net_send") {
                value_of(*e.args[1], str_);
                result = bool_;
            } else {
                if (!e.arg_inout[1]) fail(e.loc, "'" + name + "' ends with an inout bool");
                value_of(*e.args[1], bool_);
                std::set<std::string> borrowed;
                borrow_exclusively(*e.args[1], borrowed);
                result = str_;
            }
        } else if (name == "__file_read" || name == "__read_line") {
            // The last argument reports success.
            const std::size_t texts = name == "__file_read" ? 1 : 0;
            positional(e);
            if (e.args.size() != texts + 1 || !e.arg_inout.back())
                fail(e.loc, "'" + name + "' ends with an inout bool");
            if (texts) value_of(*e.args[0], str_);
            value_of(*e.args.back(), bool_);
            std::set<std::string> borrowed;
            borrow_exclusively(*e.args.back(), borrowed);
            result = str_;
        } else if (name == "__file_write") {
            by_value(e);
            expect_args(e, {str_, str_, bool_});
            result = bool_;
        } else if (name == "__args_count") {
            by_value(e);
            expect_args(e, {});
            result = int_;
        } else if (name == "__arg_at") {
            by_value(e);
            expect_args(e, {int_});
            result = str_;
        } else if (name == "__exe_path") {
            by_value(e);
            expect_args(e, {});
            result = str_;
        } else if (name == "__path_exists") {
            by_value(e);
            expect_args(e, {str_});
            result = bool_;
        } else if (name == "__run_process") {
            by_value(e);
            expect_args(e, {list_of(str_)});
            result = int_;
        } else {
            return nullptr;
        }
        e.callee = Callee::Builtin;
        return result;
    }

    const Type* str_method(Expr& e) {
        by_value(e);
        const Type* result = nullptr;
        if (e.text == "byte") {
            expect_args(e, {int_});
            result = named_.at("u8");
        } else if (e.text == "slice") {
            expect_args(e, {int_, int_});
            result = str_;
        } else if (e.text == "find") {
            expect_args(e, {str_});
            result = int_;
        } else if (e.text == "clone") {
            expect_args(e, {});
            e.callee = Callee::Clone;
            return str_;
        } else {
            fail(e.loc, "str has no method '" + e.text + "'");
        }
        e.callee = Callee::Builtin;
        return result;
    }

    void need_unsafe(const Expr& e, const std::string& what) const {
        if (unsafe_depth_ == 0) fail(e.loc, "'" + what + "' is only allowed in 'unsafe:'");
    }

    const Type* pointer_call(Expr& e, const Type* type) {
        const std::string& op = e.text;
        const Type* elem = type->elem;
        positional(e);
        by_value(e);
        std::vector<const Type*> wanted;
        const Type* result = void_;
        const bool atomic = op.rfind("atomic_", 0) == 0 || op == "compare_exchange";
        if (op == "address") {
            result = named_.at("u64");
        } else if (op == "read" || op == "volatile_read" || op == "atomic_load") {
            result = elem;
        } else if (op == "write" || op == "volatile_write" || op == "atomic_store") {
            wanted = {elem};
        } else if (op == "offset") {
            wanted = {int_};
            result = type;
        } else if (op == "atomic_add") {
            wanted = {elem};
            result = elem;
        } else if (op == "compare_exchange") {
            wanted = {elem, elem};
            result = bool_;
        } else {
            fail(e.loc, type->name + " has no method '" + op + "'");
        }
        if (op != "address") need_unsafe(e, op);
        if (atomic && (!elem->is_int() || elem->bits > 32))
            fail(e.loc, "atomic operations need an 8, 16 or 32-bit integer");
        if (e.args.size() != wanted.size())
            fail(e.loc, "'" + op + "' takes " + std::to_string(wanted.size()) + " argument(s)");
        for (std::size_t i = 0; i < wanted.size(); ++i) value_of(*e.args[i], wanted[i]);
        e.callee = Callee::Pointer;
        return result;
    }

    const Type* variant(Expr& e, const Type* type) {
        e.tag = variant_tag(type, e.text);
        if (e.tag < 0) fail(e.loc, type->name + " has no variant '" + e.text + "'");
        const Fields& fields = type->variants[static_cast<std::size_t>(e.tag)].second;
        by_value(e);
        if (fields.empty())
            fail(e.loc, "write " + e.text + " without parentheses, it has no fields");
        bool named = !e.arg_names.empty() && !e.arg_names[0].empty();
        if (named) {
            fill_fields(e, e.text, fields);
        } else {
            positional(e);
            if (e.args.size() != fields.size())
                fail(e.loc, "'" + e.text + "' has " + std::to_string(fields.size()) + " field(s)");
            for (std::size_t i = 0; i < fields.size(); ++i) {
                value_of(*e.args[i], fields[i].second);
                e.arg_names[i] = fields[i].first;
            }
        }
        e.callee = Callee::Variant;
        return type;
    }

    void fill_fields(Expr& e, const std::string& owner, const Fields& fields) {
        std::set<std::string> given;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const std::string& label = e.arg_names[i];
            if (label.empty())
                fail(e.args[i]->loc, "fields must be named: " + owner + "(field = value)");
            const Type* field = nullptr;
            for (const auto& [name, t] : fields)
                if (name == label) field = t;
            if (!field) fail(e.args[i]->loc, owner + " has no field '" + label + "'");
            if (!given.insert(label).second)
                fail(e.args[i]->loc, "field '" + label + "' given twice");
            value_of(*e.args[i], field);
        }
        for (const auto& field : fields)
            if (!given.count(field.first)) fail(e.loc, "missing field '" + field.first + "'");
    }

    const Type* construct(Expr& e, const Type* type) {
        if (type->kind == TypeKind::Enum)
            fail(e.loc, "write " + type->name + ".Variant(...)");
        by_value(e);
        fill_fields(e, e.text, type->fields);
        e.callee = Callee::Struct;
        return type;
    }
};

}  // namespace

void check(Program& program) { Checker(program).run(); }

}  // namespace dust
