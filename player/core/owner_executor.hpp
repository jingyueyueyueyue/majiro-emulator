#pragma once
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <stdexcept>
#include <chrono>

namespace majiro {
// One persistent logic thread and a bounded owner queue. Lua is transferred
// only at tick boundaries. SDL/JNI owner callbacks are serviced while the
// producer continues preparing immutable render submissions. No frame drops.
class OwnerExecutor {
    std::thread::id owner_=std::this_thread::get_id();
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::function<void()>> owner_tasks_;
    std::function<void()> work_;
    std::exception_ptr failure_;
    bool done_=true,stop_=false;
public:
    uint64_t run_us=0,wait_us=0;
    static uint64_t micros(){return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());}
    OwnerExecutor(){worker_=std::thread([this]{
        std::unique_lock lock(mutex_);
        for(;;){
            changed_.wait(lock,[&]{return stop_||bool(work_);});
            if(stop_)return;
            // std::function's moved-from state may retain a small callable.
            // Consume the slot explicitly or a completed Lua tick can run again.
            auto work=std::move(work_);work_=nullptr;lock.unlock();
            const auto started=micros();
            try{work();}catch(...){lock.lock();failure_=std::current_exception();lock.unlock();}
            run_us=micros()-started;
            lock.lock();done_=true;changed_.notify_all();
        }
    });}
    ~OwnerExecutor(){ {std::lock_guard lock(mutex_);stop_=true;changed_.notify_all();}worker_.join(); }
    bool is_owner()const{return std::this_thread::get_id()==owner_;}
    template<class F> auto call(F function)->decltype(function()){
        if(is_owner())return function();
        auto task=std::make_shared<std::packaged_task<decltype(function())()>>(std::move(function));
        auto result=task->get_future();post([task]{(*task)();});
        const auto started=micros();
        struct Wait{OwnerExecutor* self;uint64_t started;~Wait(){self->wait_us+=micros()-started;}} wait{this,started};
        return result.get();
    }
    void post(std::function<void()> task){
        if(is_owner()){task();return;}
        std::unique_lock lock(mutex_);
        const auto started=micros();
        changed_.wait(lock,[&]{return owner_tasks_.size()<2||stop_;});
        wait_us+=micros()-started;
        if(stop_)throw std::runtime_error("owner executor stopped");
        owner_tasks_.push_back(std::move(task));changed_.notify_all();
    }
    void run(std::function<void()> work,std::function<void()> parallel_owner={}){
        std::unique_lock lock(mutex_);
        if(!is_owner()||!done_)throw std::runtime_error("overlapping logic tick");
        done_=false;failure_=nullptr;run_us=wait_us=0;work_=std::move(work);changed_.notify_all();
        // The owner presents the previous immutable submission while this
        // worker computes the next tick. Service dependent owner calls below.
        if(parallel_owner){
            lock.unlock();
            try{parallel_owner();}catch(...){
                lock.lock();if(!failure_)failure_=std::current_exception();lock.unlock();
            }
            lock.lock();
        }
        while(!done_||!owner_tasks_.empty()){
            changed_.wait(lock,[&]{return done_||!owner_tasks_.empty();});
            if(owner_tasks_.empty())continue;
            auto task=std::move(owner_tasks_.front());owner_tasks_.pop_front();changed_.notify_all();
            lock.unlock();try{task();}catch(...){lock.lock();if(!failure_)failure_=std::current_exception();lock.unlock();}lock.lock();
        }
        if(failure_)std::rethrow_exception(failure_);
    }
};
}
