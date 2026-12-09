// 文件传输 IO 解耦测试（不需要 MySQL / 真实网络）：
//   1. FileIoExecutor 未启动 / 已停止时 try_submit 返回 false（路由层据此退回业务线程）
//   2. 会话内文件任务严格 FIFO 串行执行（FileService::uploads_ 无锁的前提）
//   3. 单会话待处理任务达到上限时立即返回 false（背压，不把分片堆在内存里）
//   4. 断线后（on_disconnected -> clear_file_tasks）剩余任务不再执行
#include "client_session.h"
#include "file_io_pool.h"
#include "server_config.h"

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <functional>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

// main.cpp 定义；测试链接时不包含 main.cpp，这里补上全局运行标志。
bool running = true;

namespace {
// 不用 assert 包住提交/等待操作：Release 下 assert 会把整个表达式删掉。
void check(bool ok) {
    if (!ok) {
        std::cerr << "[test_file_io_pool] check failed" << std::endl;
        std::abort();
    }
}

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
    check(!io.started());
    check(!io.try_submit([] {}));

    io.init(2, 64);
    check(io.started());

    // 2) 会话内严格 FIFO + 不并发
    {
        auto session = std::shared_ptr<client_session>(new client_session());
        std::mutex mtx;
        std::vector<int> order;
        int active = 0;
        int max_active = 0;
        int finished = 0;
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
                ++finished;
            }, 4);
            check(ok);
        }
        check(wait_until([&] {
            std::lock_guard<std::mutex> lock(mtx);
            return finished == 6; // 等执行结束，不能只等最后一个任务开始
        }));
        std::lock_guard<std::mutex> lock(mtx);
        for (int i = 0; i < static_cast<int>(order.size()); ++i) {
            check(order[static_cast<std::size_t>(i)] == i);   // 顺序不被打乱
        }
        check(max_active == 1);                              // 同一会话绝不并发
    }

    // 把两个 IO 线程都占住，模拟"业务线程仍在接客、IO 池已满"的场面
    std::atomic<bool> release{false};
    std::atomic<int> started{0};
    const auto block = [&release, &started] {
        started.fetch_add(1);
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    check(io.try_submit(block));
    check(io.try_submit(block));
    check(wait_until([&] { return started.load() == 2; }));

    // 3) 单会话队列上限：超出上限的入队立即失败（背压）
    {
        auto session = std::shared_ptr<client_session>(new client_session());
        const std::size_t cap = ServerConfig::get_instance().file_io_session_queue_max();
        std::size_t accepted = 0;
        for (std::size_t i = 0; i < cap + 4; ++i) {
            if (session->enqueue_file_task([] {}, 0)) ++accepted;
        }
        check(accepted == cap);
        session->clear_file_tasks();
    }

    // 4) 断线：清空待处理任务，剩余任务不会被执行
    std::atomic<int> executed{0};
    {
        auto session = std::shared_ptr<client_session>(new client_session());
        for (int i = 0; i < 4; ++i) {
            const bool ok = session->enqueue_file_task([&executed] { executed.fetch_add(1); }, 0);
            check(ok);
        }
        session->on_disconnected();                            // 内部会 clear_file_tasks()
        check(!session->is_online());
    }

    release.store(true);
    io.stop(); // join 全部任务后再检查；release/executed 此时仍在作用域内
    check(executed.load() == 0);
    check(!io.started());
    check(!io.try_submit([] {}));

    std::cout << "[test_file_io_pool] all checks passed." << std::endl;
    return 0;
}
