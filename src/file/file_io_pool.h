#pragma once
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>

#include "thread_pool.h"

// ============================================================
// FileIoExecutor：文件传输专用的「小 IO 线程池」。
//
// 定位：把分片写盘 / 分片读盘 / 整文件 sha256 / 存储淘汰这些阻塞磁盘操作
//       从业务线程池里摘出来，避免一次大文件上传把聊天、心跳、登录线程全堵住。
// 实现：直接复用现有 ThreadPool（自带队列上限、满则抛异常、worker 兜异常），
//       本类只做单例 + 兜底捕获，不引入新的并发机制。
// 规模：默认 2 线程。磁盘本身是串行瓶颈，线程多了只会互相抢 page cache / IO 队列；
//       真正的背压靠「单会话 FIFO 队列上限」（见 client_session::enqueue_file_task）。
// ============================================================
class FileIoExecutor {
public:
    static FileIoExecutor& get_instance();

    // 启动时调用一次（main 中：ServerConfig 加载之后、网络层启动之前）。
    // threads <= 0 表示关闭解耦（文件操作退回业务线程），队列上限 <= 0 用默认值。
    void init(int threads, std::size_t queue_max);
    // 关服时调用；ThreadPool::stop_pool 会把已入队任务跑完再返回，不会丢任务。
    void stop();

    bool started() const { return started_.load(); }

    // 提交一个 IO 任务。队列满 / 线程池已停 时返回 false（不抛异常），
    // 由调用方决定是同步兜底还是背压。
    bool try_submit(std::function<void()> task);

private:
    FileIoExecutor() = default;
    ~FileIoExecutor();
    FileIoExecutor(const FileIoExecutor&) = delete;
    FileIoExecutor& operator=(const FileIoExecutor&) = delete;

    std::shared_ptr<ThreadPool> pool_;
    std::atomic<bool> started_{false};
};
