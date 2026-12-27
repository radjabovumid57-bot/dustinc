#include "clone.hpp"

namespace dust {
namespace {

ExprPtr copy(const ExprPtr& e);
TypeExprPtr copy(const TypeExprPtr& t);
Block copy(const Block& block);
}  // namespace
std::unique_ptr<Function> clone(const Function& f);
namespace {

ExprPtr copy(const ExprPtr& e) {
    if (!e) return nullptr;
    auto out = std::make_unique<Expr>();
    out->kind = e->kind;
    out->loc = e->loc;
    out->text = e->text;
    out->value = e->value;
    out->foreign = e->foreign;
    out->spawn = e->spawn;
    out->function_ref = e->function_ref;
    for (const auto& a : e->args) out->args.push_back(copy(a));
    out->arg_names = e->arg_names;
    out->arg_inout = e->arg_inout;
    out->arg_take = e->arg_take;
    out->receiver = copy(e->receiver);
    if (e->lambda) out->lambda = clone(*e->lambda);
    return out;
}

TypeExprPtr copy(const TypeExprPtr& t) {
    if (!t) return nullptr;
    auto out = std::make_unique<TypeExpr>();
    out->loc = t->loc;
    out->name = t->name;
    out->elem = copy(t->elem);
    out->size = copy(t->size);
    for (const auto& a : t->args) out->args.push_back(copy(a));
    out->function = t->function;
    out->result = copy(t->result);
    return out;
}

StmtPtr copy(const Stmt& s) {
    auto out = std::make_unique<Stmt>();
    out->kind = s.kind;
    out->loc = s.loc;
    out->name = s.name;
    out->op = s.op;
    out->target = copy(s.target);
    out->value = copy(s.value);
    out->end = copy(s.end);
    out->annotation = copy(s.annotation);
    out->body = copy(s.body);
    out->orelse = copy(s.orelse);
    for (const Arm& a : s.arms) {
        Arm arm;
        arm.loc = a.loc;
        arm.wildcard = a.wildcard;
        arm.variant = a.variant;
        arm.qualifier = a.qualifier;
        arm.value = a.value;
        arm.negative = a.negative;
        arm.bindings = a.bindings;
        arm.body = copy(a.body);
        out->arms.push_back(std::move(arm));
    }
    return out;
}

Block copy(const Block& block) {
    Block out;
    for (const auto& s : block) out.push_back(copy(*s));
    return out;
}

}  // namespace

std::unique_ptr<Function> clone(const Function& f) {
    auto out = std::make_unique<Function>();
    out->loc = f.loc;
    out->name = f.name;
    out->type_params = f.type_params;
    out->bounds = f.bounds;
    for (const Param& p : f.params) {
        Param param;
        param.loc = p.loc;
        param.name = p.name;
        param.annotation = copy(p.annotation);
        param.inout = p.inout;
        param.take = p.take;
        param.infer = p.infer;
        out->params.push_back(std::move(param));
    }
    out->result_annotation = copy(f.result_annotation);
    out->body = copy(f.body);
    out->is_method = f.is_method;
    return out;
}

}  // namespace dust
