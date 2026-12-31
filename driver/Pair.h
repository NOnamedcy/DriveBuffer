#pragma once
#include <stdexcept>
#include "cache.h"

/* 所有磁盘先在调用方完成校验。绑定完成后再次核验两侧，异常时只撤销同一会话。 */
template<class Targets>
void BindGroup(Targets &targets,DbU64 session) {
    if(!session || targets.empty() || targets.size()>2)throw std::runtime_error("group");
    try{
        for(auto &t:targets){t->attempted=true;t->bind();}
        for(auto &t:targets)t->verify();
        if constexpr(requires{targets.front()->activate();}) {
            for(auto &t:targets)t->activate();
            for(auto &t:targets)t->verifyActive();
        }
    }catch(...){
        bool failed=false;
        for(auto it=targets.rbegin();it!=targets.rend();++it)if((*it)->attempted){
            try{
                (*it)->refresh();
                if((*it)->info.session==session)(*it)->stop(session);
            } catch(...){failed=true;}
        }
        if(failed)throw std::runtime_error("rollback-unconfirmed");
        throw;
    }
}
