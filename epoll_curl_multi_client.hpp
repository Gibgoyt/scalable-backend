#pragma once

#include <curl/curl.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <unordered_map>
#include <functional>
#include <queue>
#include <thread>
#include <mutex>
#include <atomic>
#include <memory>
#include <string>
#include <iostream>
#include <uWebSockets/Loop.h>

struct HttpRequest {
    std::string url;
    std::string method;
    std::string request_body;
    std::string response_data;
    std::string content_type;
    std::unordered_map<std::string, std::string> headers;
    std::function<void(const std::string& response, long http_code, bool success, const std::string& error)> callback;
    CURL* easy_handle;
    int timeout_seconds;
    
    HttpRequest() : method("GET"), content_type("application/json"), easy_handle(nullptr), timeout_seconds(30) {}
};

struct SocketInfo {
    curl_socket_t sockfd;
    CURL* easy_handle;
    int action;  // CURL_POLL_IN, CURL_POLL_OUT, etc.
    
    SocketInfo(curl_socket_t fd, CURL* easy, int act) 
        : sockfd(fd), easy_handle(easy), action(act) {}
};

class EpollCurlMultiClient {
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
    EpollCurlMultiClient();
    ~EpollCurlMultiClient();
    
    void start();
    void stop();
    
    // Thread-safe method to add HTTP requests
    void add_request(const std::string& url, 
                     const std::string& method = "GET",
                     const std::string& request_body = "",
                     const std::string& content_type = "application/json",
                     const std::unordered_map<std::string, std::string>& headers = {},
                     std::function<void(const std::string&, long, bool, const std::string&)> callback = nullptr,
                     int timeout_seconds = 30);
    
    // Convenience methods
    void get(const std::string& url, 
             std::function<void(const std::string&, long, bool, const std::string&)> callback,
             int timeout_seconds = 30);
    
    void post(const std::string& url,
              const std::string& request_body,
              std::function<void(const std::string&, long, bool, const std::string&)> callback,
              const std::string& content_type = "application/json",
              int timeout_seconds = 30);
    
    size_t get_active_requests_count();
    bool is_running() const { return running.load(); }
    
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

// Implementation

EpollCurlMultiClient::EpollCurlMultiClient() {
    // Initialize file descriptors to invalid values
    epoll_fd = -1;
    timer_fd = -1;
    wakeup_pipe[0] = -1;
    wakeup_pipe[1] = -1;
    
    std::cout << "🔧 Initializing libcurl..." << std::endl;
    // Initialize libcurl
    curl_global_init(CURL_GLOBAL_ALL);
    multi_handle = curl_multi_init();
    if (!multi_handle) {
        throw std::runtime_error("Failed to create curl multi handle");
    }
    std::cout << "✅ libcurl initialized" << std::endl;
    
    std::cout << "🔧 Creating epoll instance..." << std::endl;
    // Create epoll instance
    epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd == -1) {
        throw std::runtime_error("Failed to create epoll instance: " + std::string(strerror(errno)));
    }
    std::cout << "✅ epoll instance created (fd=" << epoll_fd << ")" << std::endl;
    
    std::cout << "🔧 Creating timer fd..." << std::endl;
    // Create timer for libcurl timeouts
    timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (timer_fd == -1) {
        close(epoll_fd);
        throw std::runtime_error("Failed to create timer fd: " + std::string(strerror(errno)));
    }
    std::cout << "✅ timer fd created (fd=" << timer_fd << ")" << std::endl;
    
    std::cout << "🔧 Adding timer to epoll..." << std::endl;
    // Add timer to epoll
    struct epoll_event ev;
    ev.events = EPOLLIN;
    ev.data.fd = timer_fd;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, timer_fd, &ev) == -1) {
        close(timer_fd);
        close(epoll_fd);
        throw std::runtime_error("Failed to add timer to epoll: " + std::string(strerror(errno)));
    }
    std::cout << "✅ timer added to epoll" << std::endl;
    
    std::cout << "🔧 Creating wakeup pipe..." << std::endl;
    // Create pipe for waking up event loop
    if (pipe2(wakeup_pipe, O_NONBLOCK | O_CLOEXEC) == -1) {
        close(timer_fd);
        close(epoll_fd);
        throw std::runtime_error("Failed to create wakeup pipe: " + std::string(strerror(errno)));
    }
    std::cout << "✅ wakeup pipe created (read=" << wakeup_pipe[0] << ", write=" << wakeup_pipe[1] << ")" << std::endl;
    
    std::cout << "🔧 Adding wakeup pipe to epoll..." << std::endl;
    ev.events = EPOLLIN;
    ev.data.fd = wakeup_pipe[0];
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, wakeup_pipe[0], &ev) == -1) {
        close(wakeup_pipe[0]);
        close(wakeup_pipe[1]);
        close(timer_fd);
        close(epoll_fd);
        throw std::runtime_error("Failed to add wakeup pipe to epoll: " + std::string(strerror(errno)));
    }
    std::cout << "✅ wakeup pipe added to epoll" << std::endl;
    
    std::cout << "🔧 Setting up curl callbacks..." << std::endl;
    setup_callbacks();
    std::cout << "✅ Constructor completed successfully" << std::endl;
}

EpollCurlMultiClient::~EpollCurlMultiClient() {
    stop();
    
    // Cleanup resources
    if (multi_handle) {
        curl_multi_cleanup(multi_handle);
    }
    
    if (epoll_fd != -1) close(epoll_fd);
    if (timer_fd != -1) close(timer_fd);
    if (wakeup_pipe[0] != -1) close(wakeup_pipe[0]);
    if (wakeup_pipe[1] != -1) close(wakeup_pipe[1]);
    
    curl_global_cleanup();
}

void EpollCurlMultiClient::setup_callbacks() {
    // Set socket callback - libcurl tells us which sockets to monitor
    curl_multi_setopt(multi_handle, CURLMOPT_SOCKETFUNCTION, socket_callback);
    curl_multi_setopt(multi_handle, CURLMOPT_SOCKETDATA, this);
    
    // Set timer callback - libcurl tells us when to check for timeouts
    curl_multi_setopt(multi_handle, CURLMOPT_TIMERFUNCTION, timer_callback);
    curl_multi_setopt(multi_handle, CURLMOPT_TIMERDATA, this);
    
    // Performance optimizations
    curl_multi_setopt(multi_handle, CURLMOPT_MAXCONNECTS, 200L);
    curl_multi_setopt(multi_handle, CURLMOPT_MAX_HOST_CONNECTIONS, 8L);
}

void EpollCurlMultiClient::start() {
    std::cout << "🔧 EpollCurlMultiClient::start() called" << std::endl;
    if (running.load()) {
        std::cout << "⚠️  Already running, returning" << std::endl;
        return;
    }
    
    std::cout << "🔧 Setting running flag to true" << std::endl;
    running.store(true);
    
    std::cout << "🔧 Starting worker thread..." << std::endl;
    worker_thread = std::thread([this]() {
        std::cout << "🔧 Worker thread started, calling event_loop()" << std::endl;
        this->event_loop();
        std::cout << "🔧 Worker thread exiting" << std::endl;
    });
    
    std::cout << "✅ EpollCurlMultiClient started with curl_multi_socket_action()" << std::endl;
}

void EpollCurlMultiClient::stop() {
    if (!running.load()) return;
    
    running.store(false);
    
    // Wake up the event loop
    char wake = 1;
    if (wakeup_pipe[1] != -1) {
        write(wakeup_pipe[1], &wake, 1);
    }
    
    if (worker_thread.joinable()) {
        worker_thread.join();
    }
    
    std::cout << "✅ EpollCurlMultiClient stopped" << std::endl;
}

void EpollCurlMultiClient::event_loop() {
    std::cout << "🔧 event_loop() started" << std::endl;
    struct epoll_event events[64];
    
    std::cout << "🔧 Kickstarting libcurl..." << std::endl;
    // Kickstart libcurl (REQUIRED!)
    int running_handles;
    curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
    check_completed_transfers();
    
    std::cout << "🔄 Event loop started, initial running handles: " << running_handles << std::endl;
    
    while (running.load()) {
        std::cout << "🔧 Calling epoll_wait..." << std::endl;
        int num_events = epoll_wait(epoll_fd, events, 64, 1000);
        std::cout << "🔧 epoll_wait returned " << num_events << " events" << std::endl;
        
        if (num_events == -1) {
            if (errno == EINTR) continue;
            std::cerr << "❌ epoll_wait failed: " << strerror(errno) << std::endl;
            break;
        }
        
        for (int i = 0; i < num_events; i++) {
            int fd = events[i].data.fd;
            uint32_t epoll_events = events[i].events;
            std::cout << "🔧 Processing event " << i << " for fd=" << fd << " events=" << epoll_events << std::endl;
            
            if (fd == timer_fd) {
                std::cout << "🔧 Timer event detected" << std::endl;
                // Timer expired - handle timeout
                uint64_t exp;
                while (read(timer_fd, &exp, sizeof(exp)) > 0) {
                    // Clear timer events
                }
                
                curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
                std::cout << "🔧 Timer timeout processed, running_handles=" << running_handles << std::endl;
                
                // Also call curl_multi_perform to drive transfers forward
                std::cout << "🔧 Calling curl_multi_perform after timeout..." << std::endl;
                curl_multi_perform(multi_handle, &running_handles);
                std::cout << "🔧 curl_multi_perform after timeout completed, running_handles=" << running_handles << std::endl;
                
                std::cout << "🔧 Checking for completed transfers after timeout..." << std::endl;
                check_completed_transfers();
                
            } else if (fd == wakeup_pipe[0]) {
                std::cout << "🔧 Wakeup pipe event detected - new requests available" << std::endl;
                // New requests available
                char buffer[256];
                while (read(wakeup_pipe[0], buffer, sizeof(buffer)) > 0) {
                    // Drain pipe
                }
                process_pending_requests();
                
            } else {
                std::cout << "🔧 Regular socket activity on fd=" << fd << std::endl;
                // Regular socket activity
                int action = 0;
                if (epoll_events & EPOLLIN) action |= CURL_CSELECT_IN;
                if (epoll_events & EPOLLOUT) action |= CURL_CSELECT_OUT;
                if (epoll_events & (EPOLLERR | EPOLLHUP)) action |= CURL_CSELECT_ERR;
                
                std::cout << "🔧 Calling curl_multi_socket_action with action=" << action << std::endl;
                curl_multi_socket_action(multi_handle, fd, action, &running_handles);
                std::cout << "🔧 Socket action completed, running_handles=" << running_handles << std::endl;
                
                // Also call curl_multi_perform to drive transfers forward
                std::cout << "🔧 Calling curl_multi_perform..." << std::endl;
                curl_multi_perform(multi_handle, &running_handles);
                std::cout << "🔧 curl_multi_perform completed, running_handles=" << running_handles << std::endl;
                
                std::cout << "🔧 Checking for completed transfers after socket action..." << std::endl;
                check_completed_transfers();
            }
        }
    }
    
    std::cout << "🔄 Event loop exiting" << std::endl;
}

int EpollCurlMultiClient::socket_callback(CURL* easy, curl_socket_t s, int what,
                                         void* userp, void* socketp) {
    std::cout << "🔧 socket_callback called: socket=" << s << " what=" << what << std::endl;
    EpollCurlMultiClient* client = static_cast<EpollCurlMultiClient*>(userp);
    SocketInfo* socket_info = static_cast<SocketInfo*>(socketp);
    
    struct epoll_event ev;
    ev.data.fd = s;
    
    switch (what) {
    case CURL_POLL_REMOVE:
        // Remove socket from epoll and cleanup
        if (socket_info) {
            epoll_ctl(client->epoll_fd, EPOLL_CTL_DEL, s, nullptr);
            client->socket_map.erase(s);
            curl_multi_assign(client->multi_handle, s, nullptr);
        }
        break;
        
    case CURL_POLL_IN:
        ev.events = EPOLLIN;
        goto add_or_modify;
        
    case CURL_POLL_OUT:
        ev.events = EPOLLOUT;
        goto add_or_modify;
        
    case CURL_POLL_INOUT:
        ev.events = EPOLLIN | EPOLLOUT;
        
    add_or_modify:
        if (!socket_info) {
            // New socket - create info and add to epoll
            auto new_socket_info = std::make_unique<SocketInfo>(s, easy, what);
            socket_info = new_socket_info.get();
            client->socket_map[s] = std::move(new_socket_info);
            curl_multi_assign(client->multi_handle, s, socket_info);
            
            if (epoll_ctl(client->epoll_fd, EPOLL_CTL_ADD, s, &ev) == -1) {
                std::cerr << "❌ epoll_ctl ADD failed for socket " << s << ": " << strerror(errno) << std::endl;
                return -1;
            }
        } else {
            // Existing socket - modify events
            socket_info->action = what;
            if (epoll_ctl(client->epoll_fd, EPOLL_CTL_MOD, s, &ev) == -1) {
                std::cerr << "❌ epoll_ctl MOD failed for socket " << s << ": " << strerror(errno) << std::endl;
                return -1;
            }
        }
        break;
        
    default:
        std::cerr << "❌ Unknown socket action: " << what << std::endl;
        return -1;
    }
    
    return 0;  // Success
}

int EpollCurlMultiClient::timer_callback(CURLM*, long timeout_ms, void* userp) {
    std::cout << "🔧 timer_callback called: timeout_ms=" << timeout_ms << std::endl;
    EpollCurlMultiClient* client = static_cast<EpollCurlMultiClient*>(userp);
    
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    
    if (timeout_ms >= 0) {
        // Set timer for specified timeout
        its.it_value.tv_sec = timeout_ms / 1000;
        its.it_value.tv_nsec = (timeout_ms % 1000) * 1000000L;
    } else {
        // timeout_ms == -1 means no timeout, disable timer
        // (its is already zeroed)
    }
    
    // Set the timer
    if (timerfd_settime(client->timer_fd, 0, &its, nullptr) == -1) {
        std::cerr << "❌ timerfd_settime failed: " << strerror(errno) << std::endl;
        return -1;
    }
    
    return 0;
}

void EpollCurlMultiClient::check_completed_transfers() {
    CURLMsg* msg;
    int msgs_left;
    
    std::cout << "🔧 check_completed_transfers() called" << std::endl;
    while ((msg = curl_multi_info_read(multi_handle, &msgs_left))) {
        std::cout << "🔧 Found completed transfer message, msgs_left=" << msgs_left << std::endl;
        if (msg->msg == CURLMSG_DONE) {
            CURL* easy_handle = msg->easy_handle;
            CURLcode result = msg->data.result;
            
            // Get our request data
            HttpRequest* request;
            curl_easy_getinfo(easy_handle, CURLINFO_PRIVATE, &request);
            
            if (request) {
                // Get response code
                long response_code = 0;
                curl_easy_getinfo(easy_handle, CURLINFO_RESPONSE_CODE, &response_code);
                
                // Determine success
                bool success = (result == CURLE_OK);
                std::string error = success ? "" : curl_easy_strerror(result);
                
                // Send result back to uWebSockets thread using defer
                if (request->callback) {
                    std::string response_data = std::move(request->response_data);
                    auto callback = std::move(request->callback);
                    
                    uWS::Loop::get()->defer([callback, response_data, response_code, success, error]() {
                        callback(response_data, response_code, success, error);
                    });
                }
                
                // Clean up request
                delete request;
            }
            
            // Remove from multi handle and cleanup
            curl_multi_remove_handle(multi_handle, easy_handle);
            curl_easy_cleanup(easy_handle);
        }
    }
}

void EpollCurlMultiClient::add_request(const std::string& url, 
                                      const std::string& method,
                                      const std::string& request_body,
                                      const std::string& content_type,
                                      const std::unordered_map<std::string, std::string>& headers,
                                      std::function<void(const std::string&, long, bool, const std::string&)> callback,
                                      int timeout_seconds) {
    std::cout << "🔧 add_request called: " << method << " " << url << std::endl;
    if (!running.load()) {
        std::cout << "❌ Client not running" << std::endl;
        if (callback) {
            callback("", 0, false, "Client not running");
        }
        return;
    }
    
    auto request = std::make_unique<HttpRequest>();
    request->url = url;
    request->method = method;
    request->request_body = request_body;
    request->content_type = content_type;
    request->headers = headers;
    request->callback = std::move(callback);
    request->timeout_seconds = timeout_seconds;
    
    std::cout << "🔧 Adding request to queue..." << std::endl;
    // Thread-safe queue addition
    {
        std::lock_guard<std::mutex> lock(request_mutex);
        pending_requests.push(std::move(request));
    }
    
    std::cout << "🔧 Waking up event loop..." << std::endl;
    // Wake up event loop
    char wake = 1;
    if (wakeup_pipe[1] != -1) {
        write(wakeup_pipe[1], &wake, 1);
    }
    std::cout << "🔧 Request queued and event loop woken up" << std::endl;
}

void EpollCurlMultiClient::get(const std::string& url, 
                              std::function<void(const std::string&, long, bool, const std::string&)> callback,
                              int timeout_seconds) {
    add_request(url, "GET", "", "application/json", {}, callback, timeout_seconds);
}

void EpollCurlMultiClient::post(const std::string& url,
                               const std::string& request_body,
                               std::function<void(const std::string&, long, bool, const std::string&)> callback,
                               const std::string& content_type,
                               int timeout_seconds) {
    add_request(url, "POST", request_body, content_type, {}, callback, timeout_seconds);
}

void EpollCurlMultiClient::process_pending_requests() {
    std::cout << "🔧 process_pending_requests() called" << std::endl;
    std::queue<std::unique_ptr<HttpRequest>> requests_to_process;
    
    // Move requests to local queue
    {
        std::lock_guard<std::mutex> lock(request_mutex);
        requests_to_process.swap(pending_requests);
    }
    
    std::cout << "🔧 Processing " << requests_to_process.size() << " pending requests" << std::endl;
    
    // Process each request
    while (!requests_to_process.empty()) {
        auto request = std::move(requests_to_process.front());
        requests_to_process.pop();
        
        std::cout << "🔧 Processing request: " << request->method << " " << request->url << std::endl;
        
        // Set up CURL easy handle
        CURL* easy = curl_easy_init();
        if (!easy) {
            std::cout << "❌ Failed to create curl easy handle" << std::endl;
            continue;
        }
        
        request->easy_handle = easy;
        
        // Configure request
        curl_easy_setopt(easy, CURLOPT_URL, request->url.c_str());
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, request.get());
        curl_easy_setopt(easy, CURLOPT_PRIVATE, request.get());
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT, (long)request->timeout_seconds);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(easy, CURLOPT_USERAGENT, "uWebSockets-EpollCurl/1.0");
        
        // SSL options
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
        
        // CRITICAL: Disable Expect: 100-continue to avoid delays
        curl_easy_setopt(easy, CURLOPT_EXPECT_100_TIMEOUT_MS, 0L);
        
        // Performance optimizations
        curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, 65536L);  // 64KB buffer
        curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
        
        // Set up headers
        struct curl_slist* headers_list = nullptr;
        
        // Disable Expect: 100-continue header
        headers_list = curl_slist_append(headers_list, "Expect:");
        
        // HTTP method specific setup
        if (request->method == "POST") {
            curl_easy_setopt(easy, CURLOPT_POST, 1L);
            if (!request->request_body.empty()) {
                curl_easy_setopt(easy, CURLOPT_POSTFIELDS, request->request_body.c_str());
                curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE, request->request_body.length());
            }
        } else if (request->method == "PUT") {
            curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, "PUT");
            if (!request->request_body.empty()) {
                curl_easy_setopt(easy, CURLOPT_POSTFIELDS, request->request_body.c_str());
                curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE, request->request_body.length());
            }
        } else if (request->method == "DELETE") {
            curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, "DELETE");
        }
        
        // Add content type
        if (!request->content_type.empty()) {
            std::string content_type_header = "Content-Type: " + request->content_type;
            headers_list = curl_slist_append(headers_list, content_type_header.c_str());
        }
        
        // Add custom headers
        for (const auto& [key, value] : request->headers) {
            std::string header = key + ": " + value;
            headers_list = curl_slist_append(headers_list, header.c_str());
        }
        
        if (headers_list) {
            curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers_list);
        }
        
        std::cout << "🔧 Adding handle to multi..." << std::endl;
        // Add to multi handle
        CURLMcode mcode = curl_multi_add_handle(multi_handle, easy);
        if (mcode != CURLM_OK) {
            std::cerr << "❌ Failed to add handle to multi: " << curl_multi_strerror(mcode) << std::endl;
            curl_easy_cleanup(easy);
            continue;
        }
        std::cout << "✅ Handle added to multi successfully" << std::endl;
        
        // CRITICAL: Trigger curl to start processing this handle
        int running_handles;
        std::cout << "🔧 Triggering curl_multi_socket_action to start processing..." << std::endl;
        curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
        std::cout << "🔧 curl_multi_socket_action returned, running_handles=" << running_handles << std::endl;
        
        // Check if any transfers completed immediately
        std::cout << "🔧 Checking for completed transfers..." << std::endl;
        check_completed_transfers();
        
        // Release ownership (will be cleaned up in check_completed_transfers)
        request.release();
    }
}

size_t EpollCurlMultiClient::get_active_requests_count() {
    int running_handles = 0;
    curl_multi_perform(multi_handle, &running_handles);
    return running_handles;
}

size_t EpollCurlMultiClient::write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    HttpRequest* request = static_cast<HttpRequest*>(userp);
    size_t real_size = size * nmemb;
    
    request->response_data.append(static_cast<char*>(contents), real_size);
    return real_size;
}