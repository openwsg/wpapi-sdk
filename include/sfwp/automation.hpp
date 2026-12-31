#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>

// V17 x64: one registration per control. No GUI/host objects are accessed.
// Use only with an executor and control references supplied by the same
// live instance. Call from the UI/control thread, with host-facing locks
// released. Pin the instance until the synchronous callback has returned.
namespace sfwp::automation {
static_assert(sizeof(void*)==8 && sizeof(double)==8);
using ExecCallback=int (*)(int,std::int64_t,void*,void*,void*);
struct Binding {
    ExecCallback callback=nullptr;
    std::int64_t reference=0;
    std::int64_t ref1=0;
    std::int64_t ref2=0;
};

class Gesture {
    enum Operation { notifyValue=16,notifyTouch=17,notifyRelease=18 };
    // A callback may synchronously re-enter. Never spin or wait for the
    // caller: unrelated automation and reads must remain possible.
    std::atomic_flag busy_=ATOMIC_FLAG_INIT;
    std::atomic<bool> active_{false};
    struct Guard {
        std::atomic_flag &flag;
        ~Guard(){flag.clear(std::memory_order_release);}
    };
    std::uintptr_t executor_=0;
    std::int64_t reference_=0,ref1_=0,ref2_=0;
    double last_=-1;
    bool same(const Binding& b)const noexcept {
        return executor_==reinterpret_cast<std::uintptr_t>(b.callback) &&
               reference_==b.reference && ref1_==b.ref1 && ref2_==b.ref2;
    }
    void clear() noexcept {
        active_.store(false);
        executor_=0;reference_=ref1_=ref2_=0;last_=-1;
    }
    static bool send(Binding b,Operation op,double state=0) noexcept {
        // The first refCon is a binding indicator, never a function.
        // The second is opaque, not a pointer to read or write. Touch and
        // release use registration slot 0 (not the global parameter index).
        if(!b.callback || !b.ref1)return false;
        auto token=reinterpret_cast<void*>(static_cast<std::uintptr_t>(b.ref2));
        try {
            // V17 treats these as notifications, not DSP transactions.
            // The value pointer is valid only during this synchronous call.
            (void)b.callback(op,b.reference,token,op==notifyValue?&state:nullptr,nullptr);
            return true;
        } catch(...) {return false;}
    }
public:
    // One Gesture per automation control, never shared between instances.
    // A true result means delivery was attempted and returned normally;
    // it does not prove scene persistence, audio delivery or host acceptance.
    bool active()const noexcept {return active_.load();}
    bool begin(Binding b) noexcept {
        if(busy_.test_and_set(std::memory_order_acquire))return false;
        Guard guard{busy_};
        if(active() || !send(b,notifyTouch))return false;
        executor_=reinterpret_cast<std::uintptr_t>(b.callback);
        reference_=b.reference;ref1_=b.ref1;ref2_=b.ref2;last_=-1;
        active_.store(true);
        return true;
    }
    bool value(Binding b,double state) noexcept {
        if(!std::isfinite(state) || state<0 || state>1000 ||
           busy_.test_and_set(std::memory_order_acquire))return false;
        Guard guard{busy_};
        if(!active() || !same(b) || state==last_ || !send(b,notifyValue,state))return false;
        last_=state;
        return true;
    }
    bool end(Binding b) noexcept {
        if(busy_.test_and_set(std::memory_order_acquire))return false;
        Guard guard{busy_};
        if(!active() || !same(b))return false;
        bool sent=send(b,notifyRelease);
        clear();
        return sent;
    }
    // Close with end() before normal teardown or rebinding. Use reset()
    // only if the old binding is gone; it never calls a stale executor.
    bool reset() noexcept {
        if(busy_.test_and_set(std::memory_order_acquire))return false;
        Guard guard{busy_};
        clear();return true;
    }
};
} // namespace sfwp::automation
