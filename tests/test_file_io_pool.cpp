// 文件传输 IO 解耦测试（不需要 MySQL / 真实网络）：
//   1. FileIoExecutor 未启动 / 已停止时 try_submit 返回 false（路由层据此退回业务线程）
//   2. 会话内文件任务严格 FIFO 串行执行（FileService::uploads_ 无锁的前提）
//   3. 单会话待处理任务达到上限时立即返回 false（背压，不把分片堆在内存里）
//   4. 断线后（on_disconnected -> clear_file_tasks）剩余任务不再执行
#include "client_session.h"
#include "file_io_pool.h"
#include "server_config.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

// main.cpp 定义；测试链接时不包含 main.cpp，这里补上全局运行标志。
bool running = true;

namespace {
bool wait_until(const std::function<bool()>& pred, int timeout_ms = 3000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pred();
}
} // namespace

int main() {
    auto& io = FileIoExecutor::get_instance();

    // 1) 未启动：不可提交，且不抛异常
    assert(!io.started());
    assert(!io.try_submit([] {}));

    io.init(2, 64);
    assert(io.started());

    // 2) 会话内严格 FIFO + 不并发
    {
        auto session = std::shared_ptr<client_session>(new client_session());
        std::mutex mtx;
        std::vector<int> order;
        int active = 0;
        int max_active = 0;
        for (int i = 0; i < 6; ++i) {
            const bool ok = session->enqueue_file_task([&, i] {
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    order.push_back(i);
                    ++active;
                    if (active > max_active) max_active = active;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                std::lock_guard<std::mutex> lock(mtx);
                --active;
            }, 4);
            assert(ok);
        }
        assert(wait_until([&] {
            std::lock_guard<std::mutex> lock(mtx);
            return order.size() == 6;
        }));
        std::lock_guard<std::mutex> lock(mtx);
        for (int i = 0; i < static_cast<int>(order.size()); ++i) {
            assert(order[static_cast<std::size_t>(i)] == i);   // 顺序不被打乱
        }
        assert(max_active == 1);                              // 同一会话绝不并发
    }

    // 把两个 IO 线程都占住，模拟"业务线程仍在接客、IO 池已满"的场面
    std::atomic<bool> release{false};
    const auto block = [&release] {
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    assert(io.try_submit(block));
    assert(io.try_submit(block));

    // 3) 单会话队列上限：超出上限的入队立即失败（背压）
    {
        auto session = std::shared_ptr<client_session>(new client_session());
        const std::size_t cap = ServerConfig::get_instance().file_io_session_queue_max();
        std::size_t accepted = 0;
        for (std::size_t i = 0; i < cap + 4; ++i) {
            if (session->enqueue_file_task([] {}, 0)) ++accepted;
        }
        assert(accepted == cap);
        session->clear_file_tasks();
    }

    // 4) 断线：清空待处理任务，剩余任务不会被执行
    std::atomic<int> executed{0};
    {
        auto session = std::shared_ptr<client_session>(new client_session());
        for (int i = 0; i < 4; ++i) {
            const bool ok = session->enqueue_file_task([&executed] { executed.fetch_add(1); }, 0);
            assert(ok);
        }
        session->on_disconnected();                            // 内部会 clear_file_tasks()
        assert(!session->is_online());
    }

    release.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    assert(executed.load() == 0);                             // 断线后不会再跑磁磐任务

    io.stop();
    assert(!io.started());
    assert(!io.try_submit([] {}));

    std::cout << "[test_file_io_pool] all checks passed." << std::endl;
    return 0;
}
