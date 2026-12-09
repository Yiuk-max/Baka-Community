#include "file_io_pool.h"

#include <iostream>

namespace {
constexpr int         kDefaultThreads  = 2;
constexpr std::size_t kDefaultQueueMax = 64;
} // namespace

FileIoExecutor& FileIoExecutor::get_instance() {
    static FileIoExecutor instance;
    return instance;
}

FileIoExecutor::~FileIoExecutor() {
    stop();
}

void FileIoExecutor::init(int threads, std::size_t queue_max) {
    if (started_.load()) {
        return;
    }
    if (threads <= 0) {
        // 配置成 0 视为关闭解耦：不建池，调用方会退回业务线程同步处理。
        std::cout << "[file io] disabled (file_storage.io_threads=0), "
                     "file transfers run on business threads." << std::endl;
        return;
    }
    if (queue_max == 0) {
        queue_max = kDefaultQueueMax;
    }
    pool_ = std::make_shared<ThreadPool>(threads, queue_max);
    started_.store(true);
    std::cout << "[file io] dedicated pool started: threads=" << threads
              << ", queue_max=" << queue_max << std::endl;
}

void FileIoExecutor::stop() {
    if (!started_.exchange(false)) {
        return;
    }
    if (pool_) {
        // 注意：stop_pool 会等已入队任务跑完，因此关服耗时可能等于最慢的一次整文件 sha256。
        pool_->stop_pool();
        pool_.reset();
    }
    std::cout << "[file io] dedicated pool stopped." << std::endl;
}

bool FileIoExecutor::try_submit(std::function<void()> task) {
    auto pool = pool_;
    if (!started_.load() || !pool) {
        return false;
    }
    try {
        pool->submit_task(std::move(task));
        return true;
    } catch (const std::exception& e) {
        // 队列满（或线程池已停）：交给调用方兜底，不能让它抛到业务线程上。
        std::cerr << "[file io] submit failed: " << e.what() << std::endl;
        return false;
    }
}
