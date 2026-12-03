#pragma once
#include <cstdint>
#include <functional>
#include <exception>
#include <utility>
#include <vector>

namespace majiro::render {
// Owner-thread mailbox. A single immutable frame is retained between ticks.
// A producer that submits more than one frame causes the prior frame to be
// drawn before replacement, so animation frames and draw_wait receipts retain
// their order. A failed draw never acknowledges presentation.
class OrderedPresenter {
    std::function<void()> frame_;
    std::vector<std::function<void()>> receipts_;
    std::exception_ptr failure_;
public:
    uint64_t staged=0,drawn=0,backpressure=0;
    bool pending()const{return bool(frame_);}
    void drain(){
        if(!frame_)return;
        auto frame=std::move(frame_);frame_=nullptr;
        auto receipts=std::move(receipts_);receipts_.clear();
        try{frame();}catch(...){failure_=std::current_exception();throw;}
        ++drawn;
        for(auto& receipt:receipts)receipt();
    }
    void submit(std::function<void()> frame){
        if(failure_)std::rethrow_exception(failure_);
        if(frame_){++backpressure;drain();}
        frame_=std::move(frame);++staged;
    }
    void acknowledge(std::function<void()> receipt){
        if(failure_)std::rethrow_exception(failure_);
        if(frame_)receipts_.push_back(std::move(receipt));else receipt();
    }
    void clear(){frame_=nullptr;receipts_.clear();failure_=nullptr;staged=drawn=backpressure=0;}
};
}
