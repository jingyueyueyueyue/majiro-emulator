#pragma once
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <stdexcept>
#include <chrono>
#include <type_traits>
#include <utility>

namespace majiro {
// One persistent logic thread and a bounded owner queue. Lua is transferred
// only at tick boundaries. SDL/JNI owner callbacks are serviced while the
// producer continues preparing immutable render submissions. No frame drops.
class OwnerExecutor {
    struct Completion {
        bool ready=false;
        std::exception_ptr failure;
    };
    struct Task {
        std::function<void()> invoke;
        Completion* completion;
    };
    std::thread::id owner_=std::this_thread::get_id();
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Task> owner_tasks_;
    std::function<void()> work_;
    std::exception_ptr failure_;
    bool running_=false,done_=true,stop_=false;

    void enqueue(std::function<void()> invoke,Completion* completion){
        std::unique_lock lock(mutex_);
        if(owner_tasks_.size()==2){
            const auto started=micros();
            changed_.wait(lock,[&]{return owner_tasks_.size()<2||stop_;});
            wait_us+=micros()-started;
        }
        if(stop_)throw std::runtime_error("owner executor stopped");
        owner_tasks_.push_back({std::move(invoke),completion});
        changed_.notify_all();
        if(!completion)return;
        // A synchronous task borrows the caller's stack. Even if another
        // task failed, the owner must finish this invocation before we unwind.
        const auto started=micros();
        changed_.wait(lock,[&]{return completion->ready;});
        wait_us+=micros()-started;
        if(completion->failure)std::rethrow_exception(completion->failure);
    }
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
            try{work();}catch(...){lock.lock();if(!failure_)failure_=std::current_exception();lock.unlock();}
            run_us=micros()-started;
            lock.lock();done_=true;changed_.notify_all();
        }
    });}
    ~OwnerExecutor(){ {std::lock_guard lock(mutex_);stop_=true;changed_.notify_all();}worker_.join(); }
    bool is_owner()const{return std::this_thread::get_id()==owner_;}
    template<class F> auto call(F function)->decltype(function()){
        if(is_owner())return function();
        using Result=decltype(function());
        Completion completion;
        if constexpr(std::is_void_v<Result>){
            enqueue(std::ref(function),&completion);
        }else if constexpr(std::is_reference_v<Result>){
            std::remove_reference_t<Result>* result=nullptr;
            auto invoke=[&]{auto&& value=function();result=std::addressof(value);};
            enqueue(std::ref(invoke),&completion);
            return static_cast<Result>(*result);
        }else{
            std::optional<Result> result;
            auto invoke=[&]{result.emplace(function());};
            enqueue(std::ref(invoke),&completion);
            return std::move(*result);
        }
    }
    void post(std::function<void()> task){
        if(is_owner()){task();return;}
        enqueue(std::move(task),nullptr);
    }
    void run(std::function<void()> work,std::function<void()> parallel_owner={}){
        std::unique_lock lock(mutex_);
        if(!is_owner()||running_)throw std::runtime_error("overlapping logic tick");
        if(!work)throw std::invalid_argument("empty logic tick");
        running_=true;done_=false;failure_=nullptr;run_us=wait_us=0;work_=std::move(work);changed_.notify_all();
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
            const bool full=owner_tasks_.size()==2;
            auto task=std::move(owner_tasks_.front());
            owner_tasks_.pop_front();
            if(full)changed_.notify_all();
            lock.unlock();
            std::exception_ptr error;
            try{task.invoke();}catch(...){error=std::current_exception();}
            task.invoke=nullptr;
            lock.lock();
            if(task.completion){
                task.completion->failure=std::move(error);
                task.completion->ready=true;
                changed_.notify_all();
            }else if(error&&!failure_)failure_=std::move(error);
        }
        running_=false;
        if(failure_)std::rethrow_exception(failure_);
    }
};
}
