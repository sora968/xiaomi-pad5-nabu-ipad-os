// Independent userspace experiments. No process, URL, texture or clock special cases.
#pragma once
#include <cstddef>
#include <cstdlib>
#include <type_traits>
#include <vector>

namespace h022 __attribute__((visibility("hidden"))) {
enum : unsigned { Split = 1, Handles = 2, Descriptors = 4, Transport = 8, DrawKey = 16, All = 31 };
#ifndef H022_DEFAULT_MASK
#define H022_DEFAULT_MASK (Split | Handles | Descriptors | Transport)
#endif
static_assert((H022_DEFAULT_MASK & ~All) == 0, "known feature mask");
inline unsigned mask() {
#ifdef H022_STATIC_MASK
    return H022_STATIC_MASK;
#else
    // Read once per process. Invalid input fails closed; a test never changes an
    // in-flight job's policy. Deployment must explicitly choose the same mask.
    static const unsigned value = [] {
        const char* p = std::getenv("HACKIOS_DRIVER022_MASK");
        if (!p) return unsigned(H022_DEFAULT_MASK);
        if (!*p) return 0u;
        unsigned n = 0;
        for (; *p; ++p) {
            if (*p < '0' || *p > '9') return 0u;
            n = n * 10 + unsigned(*p - '0');
            if (n > All) return 0u;
        }
        return n;
    }();
    return value;
#endif
}
inline bool enabled(unsigned bit) { return (mask() & bit) != 0; }

// Submission records live only through a synchronous Transport::call. These
// small arrays retain no BOs, mappings or memory after the function returns.
// A large workload grows on the heap; no workload is truncated at the threshold.
template<class T, size_t N> class Records {
    static_assert(std::is_trivially_copyable<T>::value, "wire records only");
    T local_[N];
    std::vector<T> heap_;
    size_t n_ = 0;
    bool localMode_;
public:
    explicit Records(bool useLocal, size_t count = 0) : localMode_(useLocal && count <= N) {
        if (localMode_) for (size_t i = 0; i < count; ++i) local_[i] = T{};
        else heap_.resize(count);
        n_ = count;
    }
    void push_back(const T& value) {
        if (localMode_ && n_ < N) local_[n_] = value;
        else {
            if (localMode_) {
                // Complete the copy before committing the transition. On OOM
                // the caller throws before any hardware submission occurs.
                heap_.reserve(N * 2);
                heap_.assign(local_, local_ + n_);
                localMode_ = false;
            }
            heap_.push_back(value);
        }
        ++n_;
    }
    size_t size() const { return n_; }
    T* data() { return localMode_ ? local_ : heap_.data(); }
    T& operator[](size_t i) { return data()[i]; }
    T* begin() { return data(); }
    T* end() { return data() + n_; }
};
}
