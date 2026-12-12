#pragma once
#include <cstdint>
#include <functional>
#include <exception>
#include <utility>
#include <vector>

namespace majiro::render {
// Owner-thread mailbox. A single immutable frame is retained between ticks.
// Explicit source boundaries draw in order. Ordinary visual updates may
// replace each other before the next display refresh. Receipts for a replaced
// update are delivered with its replacement, after a successful draw.
class OrderedPresenter {
    std::function<void()> frame_;
    // Most frames have exactly one receipt. Allocate a list only when a
    // replacement or unchanged request shares the pending display boundary.
    std::function<void()> first_receipt_;
    std::vector<std::function<void()>> additional_receipts_;
    std::exception_ptr failure_;
public:
    uint64_t staged=0,drawn=0,backpressure=0,coalesced=0;
    bool pending()const{return bool(frame_);}
    void drain(){
        if(!frame_)return;
        auto frame=std::move(frame_);frame_=nullptr;
        auto first=std::exchange(first_receipt_,nullptr);
        auto additional=std::move(additional_receipts_);
        additional_receipts_.clear();
        try{frame();}catch(...){failure_=std::current_exception();throw;}
        ++drawn;
        if(first)first();
        for(auto& receipt:additional)receipt();
    }
    void submit(std::function<void()> frame){
        if(failure_)std::rethrow_exception(failure_);
        if(frame_){++backpressure;drain();}
        frame_=std::move(frame);++staged;
    }
    void submit_latest(std::function<void()> frame){
        if(failure_)std::rethrow_exception(failure_);
        if(frame_)++coalesced;
        frame_=std::move(frame);++staged;
    }
    void acknowledge(std::function<void()> receipt){
        if(failure_)std::rethrow_exception(failure_);
        if(!frame_){receipt();return;}
        if(!first_receipt_)first_receipt_=std::move(receipt);
        else additional_receipts_.push_back(std::move(receipt));
    }
    void clear(){
        frame_=nullptr;first_receipt_=nullptr;additional_receipts_.clear();
        failure_=nullptr;staged=drawn=backpressure=coalesced=0;
    }
};
}
