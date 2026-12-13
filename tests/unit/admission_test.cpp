#include "core/admission.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>
#include <source_location>
using namespace quaxis::gateway;
namespace {
    void check(bool passed,std::source_location where=std::source_location::current()){
        if(!passed){std::cerr<<"Admission failure at "<<where.line()<<'\n';std::exit(1);}
    }
    struct Work{std::string principal;bool ready;};
}
int main(){
    FairPrincipalOrder order;
    std::array<Work,6> tasks{{{"a",true},{"a",true},{"b",true},{"c",true},{"b",true},{"a",false}}};
    const auto choose=[&]{return order.choose(tasks.begin(),tasks.end(),[](const Work& w){return w.ready;},[](const Work& w){return std::string_view(w.principal);});};
    for(auto index:{0,2,3,1,4}){
        auto it=choose();check(it==tasks.begin()+index);order.dispatched(it->principal);it->ready=false;
    }
    check(choose()==tasks.end());
    check(ordinary_worker_ceiling(4,false)==3&&ordinary_worker_ceiling(4,true)==3);
    check(ordinary_worker_ceiling(1,false)==1&&ordinary_worker_ceiling(1,true)==0);
    check(ordinary_worker_ceiling(0,false)==0);
    auto flag=std::make_shared<std::atomic<bool>>(false);
    auto permit=ControlWorkLease::acquire(flag);check(bool(permit));check(!ControlWorkLease::acquire(flag));
    auto moved=std::move(*permit);permit.reset();check(flag->load());moved.release();check(!flag->load());
    std::atomic<int> active{0},violations{0},accepted{0};
    std::vector<std::jthread> workers;
    for(int i=0;i<8;++i)workers.emplace_back([&]{for(int j=0;j<10000;++j){
        if(auto lease=ControlWorkLease::acquire(flag)){if(active.fetch_add(1)!=0)++violations;
            ++accepted;if(active.fetch_sub(1)!=1)++violations;}
        else std::this_thread::yield();
    }});
    workers.clear();check(violations==0&&accepted>0&&active==0&&!flag->load());
    std::cout<<"Fair principal admission / worker reserve / cancellation-safe permit OK\n";
}
