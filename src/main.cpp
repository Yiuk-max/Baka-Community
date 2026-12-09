#include "client_session.h"
#include "total.h"
#include "account.h"
#include "group.h"
#include "thread_pool.h"
#include "epoller.h"
#include "server_config.h"
#include "mysql_conn_pool.h"
#include "ws_server.h"
#include "redis_client.h"
#include "file_watchdog.h"
#include "file_io_pool.h"
#include <cerrno>
#include <curl/curl.h>


bool running = true;

// 原有 epoll + 自定义二进制协议网络层。
static int run_binary_server(unsigned short port){
    // Create a socket
    int server_fd = socket(AF_INET6,SOCK_STREAM,0);
    if(server_fd == -1){
        std::cerr << "Failed to create socket" << std::endl;
        return -1;
    }
    //bind the socket to an address and port
    struct sockaddr_in6 server_addr{};
    server_addr.sin6_family = AF_INET6;
    // 只监听回环：二进制层的 8080 同样不应该直接暴露公网（见 ws_server.cpp 同名注释）
    server_addr.sin6_addr = in6addr_loopback;
    server_addr.sin6_port = htons(port);
    int v6only = 0;   // 关闭 v6only，使 127.0.0.1 也能连上
    setsockopt(server_fd,IPPROTO_IPV6,IPV6_V6ONLY,&v6only,sizeof(v6only));
    int opt = 1;
    if(setsockopt(server_fd,SOL_SOCKET,SO_REUSEADDR,&opt,sizeof(opt)) == -1){
        std::cerr << "Failed to set socket options" << std::endl;
        close(server_fd);
        return 1;
    }
    if(bind(server_fd,(struct sockaddr *)&server_addr,sizeof(server_addr)) == -1){
        std::cerr << "Failed to bind socket" << std::endl;
        close(server_fd);
        return 1;
    }
    // Listen for incoming connections
    if(listen(server_fd,128) == -1){
        std::cerr << "Failed to listen on socket" << std::endl;
        close(server_fd);
        return 1;
    }
    std::cout << "Server is listening on port " << port << "..." << std::endl;

    // 在主线程中创建并运行 Main Reactor
    main_reactor main_react(server_fd);

    std::cout << "Main reactor started on thread " << std::this_thread::get_id() << std::endl;

    // 主线程将阻塞在这里处理 Accept 事件
    main_react.loop();

    // 说明：sub_reactor 各自持有自己的线程池，由 main_reactor 负责其生命周期。
    close(server_fd);
    std::cout << "Server stopped." << std::endl;
    return 0;
}

int main(){
    // libcurl 全局初始化（Resend 发信用）：必须在任何线程启动前调用一次，多线程下才安全
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        std::cerr << "[main] curl_global_init failed, email sending disabled." << std::endl;
    }

    // 启动时读取 configure.json（net_layer / 心跳 / websocket / database）
    ServerConfig::get_instance().load("configure.json");

    // 初始化 MySQL 连接池（两套网络层共用）
    MySQL_Conn_Pool::get_instance().init();

    // 初始化 Redis 连接池（缓存层用；enabled=false 时为空操作）
    RedisPool::get_instance().init();

    // 启动文件传输 watchdog：定期清理超时会话与 tmp 临时文件。
    FileTransferWatchdog::get_instance().start();

    // 文件传输专用小 IO 池：必须在两套网络层接客之前初始化，
    // 否则第一波上传会因为池未启动而退回业务线程。
    FileIoExecutor::get_instance().init(ServerConfig::get_instance().file_io_threads(),
                                        ServerConfig::get_instance().file_io_queue_max());

    const std::string net_layer = ServerConfig::get_instance().net_layer();
    int result = 0;
    if (net_layer == "websocket") {
        result = run_websocket_server(8080);
    } else if (net_layer == "binary") {
        result = run_binary_server(8080);
    } else {
        std::cerr << "[main] invalid net_layer: '" << net_layer
                  << "' (expected 'binary' or 'websocket')" << std::endl;
        result = 1;
    }

    // 必须在 main 返回前 join watchdog；否则 std::thread 析构会触发 std::terminate。
    FileTransferWatchdog::get_instance().stop();
    // 网络层已停（其中会 stop 各自的业务池），最后停文件 IO 池：
    // 此时不会再有新的文件任务提交，stop_pool 会把队列里剩下的任务跑完再返回。
    FileIoExecutor::get_instance().stop();
    curl_global_cleanup();
    return result;
}
