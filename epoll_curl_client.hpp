#pragma once

#include <curl/curl.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <fcntl.h>
#include <unordered_map>
#include <functional>
#include <queue>
#include <thread>
#include <mutex>
#include <atomic>
#include <memory>
#include <string>
#include <cstring>
#include <iostream>
#include <uWebSockets/Loop.h>

struct HttpRequest {
    std::string url;
    std::string request_body;
    std::string response_data;
    std::string content_type;
    std::function<void(const std::string&, long http_code, bool success, const std::string& error)> callback;
    CURL* easy_handle;
    int timeout_seconds;
    
    HttpRequest() : easy_handle(nullptr), timeout_seconds(30) {}
};

struct SocketInfo {
    curl_socket_t sockfd;
    CURL* easy_handle;
    int action;  // CURL_POLL_IN, CURL_POLL_OUT, etc.
    
    SocketInfo(curl_socket_t fd, CURL* easy, int act) 
        : sockfd(fd), easy_handle(easy), action(act) {}
};

class EpollCurlClient {
private:
    CURLM* multi_handle;
    int epoll_fd;
    int timer_fd;
    std::thread worker_thread;
    std::atomic<bool> running{false};
    
    // Socket management
    std::unordered_map<curl_socket_t, std::unique_ptr<SocketInfo>> socket_map;
    
    // Request queue for thread-safe communication
    std::queue<std::unique_ptr<HttpRequest>> pending_requests;
    std::mutex request_mutex;
    int wakeup_pipe[2];  // For signaling new requests
    
public:
    EpollCurlClient();
    ~EpollCurlClient();
    
    void start();
    void stop();
    
    // Thread-safe method to add HTTP requests
    void add_request(const std::string& url, 
                     const std::string& request_body,
                     const std::string& content_type,
                     std::function<void(const std::string&, long, bool, const std::string&)> callback,
                     int timeout_seconds = 30);
    
private:
    void event_loop();
    void setup_callbacks();
    void process_pending_requests();
    void check_completed_transfers();
    void cleanup_socket(curl_socket_t s);
    
    // Static callback functions (required by libcurl)
    static int socket_callback(CURL* easy, curl_socket_t s, int what,
                              void* userp, void* socketp);
    static int timer_callback(CURLM* multi, long timeout_ms, void* userp);
    static size_t write_callback(void* contents, size_t size, size_t nmemb,
                                void* userp);
};