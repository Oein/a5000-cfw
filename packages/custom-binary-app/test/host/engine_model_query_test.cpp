// Run engine_model_query_test.py to compile these model API mocks.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <new>
#include <assert.h>

namespace fake {
enum Response { NUMBER, BOOL, MISSING, FAILED, SHARED, ALIASED_INPUT };
struct Param { int prefix[3]; int value; };
struct List {
    int owners;
    unsigned id;
    Param *param;
};
static Response reply;
static int lists, params, constructed, destroyed, reads, boolReads;
static bool failInput;
static List *shared;

List *list(const void *storage) {
    List *result;
    memcpy(&result, storage, sizeof result);
    return result;
}
void store(void *storage, List *next) { memcpy(storage, &next, sizeof next); }
void *construct(void *storage) {
    auto *result = (List *)calloc(1,sizeof(List));
    assert(result);
    result->owners = 1;
    store(storage,result);
    ++lists;
    ++constructed;
    return storage;
}
void release(void *storage) {
    auto *l = list(storage);
    assert(l && l->owners > 0);
    if (--l->owners == 0) {
        if (l->param) { free(l->param); --params; }
        free(l);
        --lists;
    }
    store(storage,nullptr);
}
void *destroy(void *storage) {
    release(storage);
    ++destroyed;
    return storage;
}
void *integer(void *param, int value) {
    static_cast<Param *>(param)->value = value;
    return param;
}
void add(void *storage, unsigned long id, void *param) {
    auto *l = list(storage);
    assert(!l->param && param);
    l->id = id;
    l->param = (Param *)param;
    ++params;
}
void *get(const void *storage, unsigned int id) {
    const auto *l = list(storage);
    return l->id == id ? l->param : nullptr;
}
void *getBool(const void *storage, unsigned int id) {
    ++boolReads;
    return get(storage,id);
}
int query(const char *model, unsigned long, void *out, void *in, void *) {
    assert(model && strcmp(model, "test/model") == 0);
    ++reads;
    if (in) {
        const auto *l = list(in);
        assert(l && l->id == 10 && l->param && l->param->value == 47);
    }
    if (reply == SHARED) {
        release(out);
        ++shared->owners;
        store(out,shared);
        return 1;
    }
    if (reply == ALIASED_INPUT) {
        assert(in);
        release(out);
        List *owned = list(in);
        ++owned->owners;
        store(out, owned);
        return 1;
    }
    if (reply != MISSING) {
        auto *p = (Param *)malloc(sizeof(Param));
        assert(p);
        p->value = reply == BOOL ? 0 : 12;
        add(out,22,p);
    }
    return reply == FAILED ? 0 : 1;
}
} // namespace fake

void *operator new(size_t n, const std::nothrow_t &) noexcept {
    if (fake::failInput) return nullptr;
    return malloc(n);
}

#define private public
#include "engine_fake.h"
#undef private

static bool check(const char *label, bool ok, int live = 0, int parameters = 0) {
    ok &= fake::lists == live && fake::params == parameters;
    printf("%s %s (lists %d, parameters %d)\n",ok ? "PASS" : "FAIL",label,fake::lists,fake::params);
    return ok;
}

int main() {
    a5kinproc::Engine engine;
    const char *model = "test/model";
    int v = -19;
    if (!check("unresolved engine allocates nothing", !engine.readModelParam(model,1,22,&v) && v == -19)) return 1;
    bool b = true;
    if (!check("unresolved Boolean and input read allocate nothing",
               !engine.readModelBool(model,1,22,&b) && !engine.readModelParamIn(model,1,10,47,22,&v))) return 1;
    engine.ok_ = true;

    fake::reply = fake::NUMBER;
    if (!check("copy numeric output before release", engine.readModelParam(model,1,22,&v) && v == 12)) return 1;
    unsigned ids[] = {22,23};
    int values[] = {-19, 73};
    if (!check("copy available values and preserve defaults", engine.readModelParams(model,1,ids,values,2) == 1 &&
               values[0] == 12 && values[1] == 73)) return 1;

    fake::reply = fake::MISSING;
    v = -19;
    if (!check("release an empty output list", !engine.readModelParam(model,1,22,&v) && v == -19)) return 1;
    fake::reply = fake::FAILED;
    if (!check("release an output partially filled before a failed query",
               !engine.readModelParam(model,1,22,&v) && v == -19)) return 1;
    fake::reply = fake::BOOL;
    b = true;
    if (!check("read typed Boolean and release", engine.readModelBool(model,1,22,&b) && !b && fake::boolReads == 1)) return 1;
    fake::reply = fake::MISSING;
    if (!check("release typed query when field missing", !engine.readModelBool(model,1,22,&b))) return 1;
    fake::reply = fake::FAILED;
    if (!check("release a partially filled failed Boolean query",
               !engine.readModelBool(model,1,22,&b) && !b)) return 1;

    fake::reply = fake::NUMBER;
    if (!check("admit input parameter and release both lists",
               engine.readModelParamIn(model,1,10,47,22,&v) && v == 12)) return 1;
    if (!check("optional scalar destination still releases the two lists",
               engine.readModelParamIn(model,1,10,47,22,nullptr))) return 1;
    fake::reply = fake::ALIASED_INPUT;
    if (!check("shared input and output destroy their parameter exactly once",
               engine.readModelParamIn(model,1,10,47,10,&v) && v == 47)) return 1;
    fake::reply = fake::BOOL;
    b = true;
    if (!check("read typed Boolean with owned input",
               engine.readModelBoolIn(model,1,10,47,22,&b) && !b)) return 1;
    fake::reply = fake::MISSING;
    if (!check("release owned input on absent output",
               !engine.readModelParamIn(model,1,10,47,22,&v))) return 1;
    fake::reply = fake::FAILED;
    if (!check("release input and partially filled output on failure",
               !engine.readModelParamIn(model,1,10,47,22,&v))) return 1;
    const int prepared = fake::constructed;
    const int readsBefore = fake::reads;
    fake::failInput = true;
    if (!check("allocation failure leaves no initialized lists or query",
               !engine.readModelParamIn(model,1,10,47,22,&v) &&
               fake::constructed == prepared && fake::reads == readsBefore)) return 1;
    fake::failInput = false;
    if (!check("null model with input is rejected before allocation",
               !engine.readModelParamIn(nullptr,1,10,47,22,&v) && fake::constructed == prepared)) return 1;

    void *storage[1] = {};
    fake::construct(storage);
    fake::shared = fake::list(storage);
    auto *sharedParam = (fake::Param *)malloc(sizeof(fake::Param));
    sharedParam->value = 19;
    fake::add(storage,22,sharedParam);
    fake::reply = fake::SHARED;
    if (!check("release reference without freeing an engine-held list",
               engine.readModelParam(model,1,22,&v) && v == 19 && fake::shared->owners == 1,1,1)) return 1;
    if (!check("two-list query releases only its reference to a shared response",
               engine.readModelParamIn(model,1,10,47,22,&v) && v == 19 && fake::shared->owners == 1,1,1)) return 1;
    fake::destroy(storage);
    return !check("only engine owner releases the shared parameter",
                  fake::constructed == fake::destroyed);
}
