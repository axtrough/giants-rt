#pragma once

// Copies of big blocks of memory, made by a thread of their own while the caller goes on. All are there after Finish().
// What it writes to has to stay where it is until then, and what it reads as it is.

#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace native_capture {

class LaterCopies {
 public:
  // swapped: 16-bit words whose bytes change places.
  struct Copy {
    void* to;
    const void* from;
    size_t bytes;
    bool swapped;
  };

  static void Make(const Copy& copy) {
    if (!copy.swapped) {
      std::memcpy(copy.to, copy.from, copy.bytes);
      return;
    }
    uint16_t* const to = static_cast<uint16_t*>(copy.to);
    const uint8_t* const from = static_cast<const uint8_t*>(copy.from);
    for (size_t i = 0; i < copy.bytes / 2; ++i) {
      uint16_t word;
      std::memcpy(&word, from + i * 2, 2);
      to[i] = uint16_t(word << 8 | word >> 8);
    }
  }

  // Handed over some at a time: waking the thread costs the caller more than a small copy.
  void Add(const Copy& copy) {
    waiting_.push_back(copy);
    waiting_bytes_ += copy.bytes;
    if (waiting_bytes_ >= 256 << 10) HandOver();
  }

  // The caller helps with what is left.
  void Finish() {
    if (!waiting_.empty()) HandOver();
    std::unique_lock lock(mutex_);
    Work(lock);
    done_.wait(lock, [&] { return !running_; });
    copies_.clear();
    next_ = 0;
  }

 private:
  void HandOver() {
    {
      std::lock_guard lock(mutex_);
      copies_.insert(copies_.end(), waiting_.begin(), waiting_.end());
    }
    waiting_.clear();
    waiting_bytes_ = 0;
    if (!started_) {
      started_ = true;
      std::thread([this] {
        std::unique_lock lock(mutex_);
        for (;;) {
          more_.wait(lock, [&] { return next_ < copies_.size(); });
          Work(lock);
        }
      }).detach();
    }
    more_.notify_one();
  }
  void Work(std::unique_lock<std::mutex>& lock) {
    while (next_ < copies_.size()) {
      const Copy copy = copies_[next_++];
      ++running_;
      lock.unlock();
      Make(copy);
      lock.lock();
      if (!--running_) done_.notify_all();
    }
  }

  std::vector<Copy> waiting_;  // the caller's
  size_t waiting_bytes_ = 0;
  bool started_ = false;
  std::mutex mutex_;  // of all below
  std::condition_variable more_, done_;
  std::vector<Copy> copies_;
  size_t next_ = 0;
  int running_ = 0;
};

}  // namespace native_capture
