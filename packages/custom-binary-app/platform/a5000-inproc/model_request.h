// A request to a stock model with typed parameters. The event owns the list after send().
#pragma once
#include "engine.h"
#include <new>

namespace a5kinproc {

class ModelRequest {
public:
    explicit ModelRequest(Engine *eng) : eng_(eng), list_(::operator new(8)) { ((One)((eng->libObj() + OFF_ParamList_ctor) | 1))(list_); }
    ModelRequest &number(unsigned id, int v)          { return add(id, OFF_PrmNumber, (void *)(long)v); }
    ModelRequest &flag(unsigned id, bool v)           { return add(id, OFF_PrmBool, (void *)(long)v); }
    ModelRequest &text(unsigned id, const char *s)    { return add(id, OFF_PrmString, (void *)s); }
    ModelRequest &content(unsigned id, int group, int item) {       // PrmCntInfoList of one picture
        void *p = ::operator new(0x5C);
        ((void *(*)(void *, int, int))((eng_->libObj() + OFF_PrmCntInfoList) | 1))(p, group, item);
        ((void (*)(void *, unsigned long, void *))((eng_->libObj() + OFF_ParamList_add) | 1))(list_, id, p);
        return *this;
    }
    int send(const char *model, unsigned long cmd) {
        return ((int (*)(const char *, unsigned long, void *))((eng_->libObj() + OFF_requestModelExecute) | 1))(model, cmd, list_);
    }
private:
    enum : unsigned long { OFF_PrmNumber = 0x2DA97C, OFF_PrmBool = 0x2DBC54, OFF_PrmString = 0x2DD12C, OFF_PrmCntInfoList = 0x38C3DC };
    typedef void *(*One)(void *);
    ModelRequest &add(unsigned id, unsigned long ctor, void *v) {
        void *p = ::operator new(0x14);
        ((void *(*)(void *, void *))((eng_->libObj() + ctor) | 1))(p, v);
        ((void (*)(void *, unsigned long, void *))((eng_->libObj() + OFF_ParamList_add) | 1))(list_, id, p);
        return *this;
    }
    Engine *eng_;
    void *list_;
};

} // namespace a5kinproc
