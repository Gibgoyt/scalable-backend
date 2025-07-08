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
#include <print>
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
    int action;
    bool in_epoll;
    
    SocketInfo(curl_socket_t fd, CURL* easy, int act) 
        : sockfd(fd), easy_handle(easy), action(act), in_epoll(false) {}
};

class TrueEventDrivenCurl {
private:
    CURLM* multi_handle;
    int epoll_fd;
    int timer_fd;
    int wakeup_pipe[2];
    std::thread worker_thread;
    std::atomic<bool> running{false};
    uWS::Loop* uws_loop;  // Store the uWS loop reference
    
    // Socket management - properly tracks epoll registration
    std::unordered_map<curl_socket_t, std::unique_ptr<SocketInfo>> socket_map;
    
    // Request queue for thread-safe communication
    std::queue<std::unique_ptr<HttpRequest>> pending_requests;
    std::mutex request_mutex;
    
public:
    TrueEventDrivenCurl(uWS::Loop* loop = nullptr);
    ~TrueEventDrivenCurl();
    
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
    void handle_socket_event(curl_socket_t sockfd, int epoll_events);
    void handle_timer_event();
    void cleanup_socket(curl_socket_t s);
    
    // Static callback functions (required by libcurl)
    static int socket_callback(CURL* easy, curl_socket_t s, int what,
                              void* userp, void* socketp);
    static int timer_callback(CURLM* multi, long timeout_ms, void* userp);
    static size_t write_callback(void* contents, size_t size, size_t nmemb,
                                void* userp);
};

// Implementation

TrueEventDrivenCurl::TrueEventDrivenCurl(uWS::Loop* loop) : uws_loop(loop) {
    // Initialize file descriptors
    epoll_fd = -1;
    timer_fd = -1;
    wakeup_pipe[0] = -1;
    wakeup_pipe[1] = -1;
    
    // Use provided loop or get current one
    if (!uws_loop) {
        uws_loop = uWS::Loop::get();
    }
    
    std::print("🔧 Creating TRUE event-driven curl client...\n");
    
    // Initialize libcurl
    curl_global_init(CURL_GLOBAL_ALL);
    multi_handle = curl_multi_init();
    if (!multi_handle) {
        throw std::runtime_error("Failed to create curl multi handle");
    }
    
    // Create epoll instance
    epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd == -1) {
        throw std::runtime_error("Failed to create epoll instance: " + std::string(strerror(errno)));
    }
    
    // Create timer for libcurl timeouts using timerfd
    timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (timer_fd == -1) {
        close(epoll_fd);
        throw std::runtime_error("Failed to create timer fd: " + std::string(strerror(errno)));
    }
    
    // Add timer to epoll
    struct epoll_event ev;
    ev.events = EPOLLIN;
    ev.data.fd = timer_fd;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, timer_fd, &ev) == -1) {
        close(timer_fd);
        close(epoll_fd);
        throw std::runtime_error("Failed to add timer to epoll: " + std::string(strerror(errno)));
    }
    
    // Create pipe for waking up event loop
    if (pipe2(wakeup_pipe, O_NONBLOCK | O_CLOEXEC) == -1) {
        close(timer_fd);
        close(epoll_fd);
        throw std::runtime_error("Failed to create wakeup pipe: " + std::string(strerror(errno)));
    }
    
    ev.events = EPOLLIN;
    ev.data.fd = wakeup_pipe[0];
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, wakeup_pipe[0], &ev) == -1) {
        close(wakeup_pipe[0]);
        close(wakeup_pipe[1]);
        close(timer_fd);
        close(epoll_fd);
        throw std::runtime_error("Failed to add wakeup pipe to epoll: " + std::string(strerror(errno)));
    }
    
    setup_callbacks();
    std::print("✅ TRUE event-driven curl client initialized\n");
}

TrueEventDrivenCurl::~TrueEventDrivenCurl() {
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

void TrueEventDrivenCurl::setup_callbacks() {
    // Set socket callback - libcurl tells us which sockets to monitor
    curl_multi_setopt(multi_handle, CURLMOPT_SOCKETFUNCTION, socket_callback);
    curl_multi_setopt(multi_handle, CURLMOPT_SOCKETDATA, this);
    
    // Set timer callback - libcurl tells us when to check for timeouts
    curl_multi_setopt(multi_handle, CURLMOPT_TIMERFUNCTION, timer_callback);
    curl_multi_setopt(multi_handle, CURLMOPT_TIMERDATA, this);
    
    // Performance optimizations
    curl_multi_setopt(multi_handle, CURLMOPT_MAXCONNECTS, 200L);
    curl_multi_setopt(multi_handle, CURLMOPT_MAX_HOST_CONNECTIONS, 8L);
    curl_multi_setopt(multi_handle, CURLMOPT_PIPELINING, CURLPIPE_MULTIPLEX);
}

void TrueEventDrivenCurl::start() {
    if (running.load()) return;
    
    running.store(true);
    worker_thread = std::thread([this]() {
        this->event_loop();
    });
    
    std::print("✅ TRUE event-driven curl client started\n");
}

void TrueEventDrivenCurl::stop() {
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
    
    std::print("✅ TRUE event-driven curl client stopped\n");
}

void TrueEventDrivenCurl::event_loop() {
    struct epoll_event events[64];
    
    std::print("🔄 TRUE event-driven loop started\n");
    
    while (running.load()) {
        // TRUE event-driven: wait for actual events, no polling
        int num_events = epoll_wait(epoll_fd, events, 64, -1);  // Infinite timeout
        
        if (num_events == -1) {
            if (errno == EINTR) continue;
            std::print(stderr, "❌ epoll_wait failed: {}\n", strerror(errno));
            break;
        }
        
        std::print("🔧 Processing {} events\n", num_events);
        
        for (int i = 0; i < num_events; i++) {
            int fd = events[i].data.fd;
            uint32_t epoll_events = events[i].events;
            
            if (fd == timer_fd) {
                std::print("⏰ Timer event\n");
                handle_timer_event();
            } else if (fd == wakeup_pipe[0]) {
                std::print("📬 New requests available\n");
                // Drain pipe
                char buffer[256];
                while (read(wakeup_pipe[0], buffer, sizeof(buffer)) > 0) {}
                process_pending_requests();
            } else {
                std::print("🔌 Socket event on fd={}\n", fd);
                handle_socket_event(fd, epoll_events);
            }
        }
        
        // After processing events, check for completed transfers
        check_completed_transfers();
    }
    
    std::print("🔄 TRUE event-driven loop exiting\n");
}

int TrueEventDrivenCurl::socket_callback(CURL* easy, curl_socket_t s, int what,
                                        void* userp, void* socketp) {
    TrueEventDrivenCurl* client = static_cast<TrueEventDrivenCurl*>(userp);
    SocketInfo* socket_info = static_cast<SocketInfo*>(socketp);
    
    std::print("🔧 Socket callback: fd={} what={}\n", s, what);
    
    if (what == CURL_POLL_REMOVE) {
        std::print("🗑️ Removing socket {} from epoll\n", s);
        if (socket_info && socket_info->in_epoll) {
            epoll_ctl(client->epoll_fd, EPOLL_CTL_DEL, s, nullptr);
        }
        client->socket_map.erase(s);
        curl_multi_assign(client->multi_handle, s, nullptr);
        return 0;
    }
    
    // Map libcurl events to epoll events
    struct epoll_event ev;
    ev.events = 0;
    ev.data.fd = s;
    
    if (what & CURL_POLL_IN) ev.events |= EPOLLIN;
    if (what & CURL_POLL_OUT) ev.events |= EPOLLOUT;
    ev.events |= EPOLLERR | EPOLLHUP;  // Always monitor errors
    
    if (!socket_info) {
        // New socket - create info and add to epoll
        auto new_socket_info = std::make_unique<SocketInfo>(s, easy, what);
        socket_info = new_socket_info.get();
        client->socket_map[s] = std::move(new_socket_info);
        curl_multi_assign(client->multi_handle, s, socket_info);
        
        std::print("➕ Adding socket {} to epoll\n", s);
        if (epoll_ctl(client->epoll_fd, EPOLL_CTL_ADD, s, &ev) == 0) {
            socket_info->in_epoll = true;
        } else {
            std::print(stderr, "❌ Failed to add socket to epoll: {}\n", strerror(errno));
            return -1;
        }
    } else {
        // Existing socket - modify events
        socket_info->action = what;
        if (socket_info->in_epoll) {
            std::print("🔄 Modifying socket {} in epoll\n", s);
            if (epoll_ctl(client->epoll_fd, EPOLL_CTL_MOD, s, &ev) == -1) {
                std::print(stderr, "❌ Failed to modify socket in epoll: {}\n", strerror(errno));
                return -1;
            }
        }
    }
    
    return 0;
}

int TrueEventDrivenCurl::timer_callback(CURLM*, long timeout_ms, void* userp) {
    TrueEventDrivenCurl* client = static_cast<TrueEventDrivenCurl*>(userp);
    
    std::print("⏰ Timer callback: timeout_ms={}\n", timeout_ms);
    
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    
    if (timeout_ms >= 0) {
        // Set timer for specified timeout
        its.it_value.tv_sec = timeout_ms / 1000;
        its.it_value.tv_nsec = (timeout_ms % 1000) * 1000000L;
    }
    // timeout_ms == -1 means no timeout, timer is already zeroed
    
    if (timerfd_settime(client->timer_fd, 0, &its, nullptr) == -1) {
        std::print(stderr, "❌ timerfd_settime failed: {}\n", strerror(errno));
        return -1;
    }
    
    return 0;
}

void TrueEventDrivenCurl::handle_timer_event() {
    // Clear timer
    uint64_t exp;
    while (read(timer_fd, &exp, sizeof(exp)) > 0) {}
    
    // Handle timeout
    int running_handles;
    curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
    std::print("⏰ Timer processed, running_handles={}\n", running_handles);
}

void TrueEventDrivenCurl::handle_socket_event(curl_socket_t sockfd, int epoll_events) {
    int action = 0;
    if (epoll_events & EPOLLIN) action |= CURL_CSELECT_IN;
    if (epoll_events & EPOLLOUT) action |= CURL_CSELECT_OUT;
    if (epoll_events & (EPOLLERR | EPOLLHUP)) action |= CURL_CSELECT_ERR;
    
    int running_handles;
    curl_multi_socket_action(multi_handle, sockfd, action, &running_handles);
    std::print("🔌 Socket processed, running_handles={}\n", running_handles);
}

void TrueEventDrivenCurl::check_completed_transfers() {
    CURLMsg* msg;
    int msgs_left;
    
    std::print("🔍 Checking for completed transfers...\n");
    while ((msg = curl_multi_info_read(multi_handle, &msgs_left))) {
        if (msg->msg == CURLMSG_DONE) {
            std::print("✅ Transfer completed!\n");
            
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
                
                std::print("📊 Response: code={} success={} size={}\n", 
                          response_code, success, request->response_data.size());
                
                // Send result back to uWebSockets thread using defer
                if (request->callback) {
                    std::string response_data = std::move(request->response_data);
                    auto callback = std::move(request->callback);
                    
                    std::print("🔄 Deferring callback to uWS thread...\n");
                    if (uws_loop) {
                        uws_loop->defer([callback, response_data, response_code, success, error]() {
                            std::print("📤 Executing callback in uWS thread\n");
                            callback(response_data, response_code, success, error);
                        });
                    } else {
                        std::print("❌ No uWS loop available, calling callback directly\n");
                        callback(response_data, response_code, success, error);
                    }
                    std::print("📤 Callback scheduled\n");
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

void TrueEventDrivenCurl::add_request(const std::string& url, 
                                     const std::string& method,
                                     const std::string& request_body,
                                     const std::string& content_type,
                                     const std::unordered_map<std::string, std::string>& headers,
                                     std::function<void(const std::string&, long, bool, const std::string&)> callback,
                                     int timeout_seconds) {
    if (!running.load()) {
        if (callback) {
            callback("", 0, false, "Client not running");
        }
        return;
    }
    
    std::print("📝 Adding request: {} {}\n", method, url);
    
    auto request = std::make_unique<HttpRequest>();
    request->url = url;
    request->method = method;
    request->request_body = request_body;
    request->content_type = content_type;
    request->headers = headers;
    request->callback = std::move(callback);
    request->timeout_seconds = timeout_seconds;
    
    // Thread-safe queue addition
    {
        std::lock_guard<std::mutex> lock(request_mutex);
        pending_requests.push(std::move(request));
    }
    
    // Wake up event loop
    char wake = 1;
    if (wakeup_pipe[1] != -1) {
        write(wakeup_pipe[1], &wake, 1);
    }
}

void TrueEventDrivenCurl::get(const std::string& url, 
                             std::function<void(const std::string&, long, bool, const std::string&)> callback,
                             int timeout_seconds) {
    add_request(url, "GET", "", "application/json", {}, callback, timeout_seconds);
}

void TrueEventDrivenCurl::post(const std::string& url,
                              const std::string& request_body,
                              std::function<void(const std::string&, long, bool, const std::string&)> callback,
                              const std::string& content_type,
                              int timeout_seconds) {
    add_request(url, "POST", request_body, content_type, {}, callback, timeout_seconds);
}

void TrueEventDrivenCurl::process_pending_requests() {
    std::queue<std::unique_ptr<HttpRequest>> requests_to_process;
    
    // Move requests to local queue
    {
        std::lock_guard<std::mutex> lock(request_mutex);
        requests_to_process.swap(pending_requests);
    }
    
    std::print("🔄 Processing {} pending requests\n", requests_to_process.size());
    
    // Process each request
    while (!requests_to_process.empty()) {
        auto request = std::move(requests_to_process.front());
        requests_to_process.pop();
        
        // Set up CURL easy handle
        CURL* easy = curl_easy_init();
        if (!easy) continue;
        
        request->easy_handle = easy;
        
        // Configure request
        curl_easy_setopt(easy, CURLOPT_URL, request->url.c_str());
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, request.get());
        curl_easy_setopt(easy, CURLOPT_PRIVATE, request.get());
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT, (long)request->timeout_seconds);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(easy, CURLOPT_USERAGENT, "TRUE-EventDriven-Curl/1.0");
        
        // Debug options (disabled for cleaner output)
        // curl_easy_setopt(easy, CURLOPT_VERBOSE, 1L);
        
        // SSL options - disable for testing
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
        
        // CRITICAL: Disable Expect: 100-continue
        curl_easy_setopt(easy, CURLOPT_EXPECT_100_TIMEOUT_MS, 0L);
        
        // Performance optimizations
        curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, 65536L);
        curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2_0);
        
        // Force IPv4 to avoid IPv6 network issues
        curl_easy_setopt(easy, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
        
        // Set up headers
        struct curl_slist* headers_list = nullptr;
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
        
        // Add to multi handle - this will trigger socket callbacks
        CURLMcode mcode = curl_multi_add_handle(multi_handle, easy);
        if (mcode != CURLM_OK) {
            std::print(stderr, "❌ Failed to add handle to multi: {}\n", curl_multi_strerror(mcode));
            curl_easy_cleanup(easy);
            continue;
        }
        
        std::print("✅ Request added to multi handle\n");
        
        // CRITICAL: Kickstart the transfer to trigger socket callbacks
        int running_handles;
        std::print("🔧 Kickstarting transfer...\n");
        curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
        std::print("🔧 Kickstart complete, running_handles={}\n", running_handles);
        
        // Release ownership (will be cleaned up in check_completed_transfers)
        request.release();
    }
}

size_t TrueEventDrivenCurl::get_active_requests_count() {
    int running_handles = 0;
    curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
    return running_handles;
}

size_t TrueEventDrivenCurl::write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    HttpRequest* request = static_cast<HttpRequest*>(userp);
    size_t real_size = size * nmemb;
    
    request->response_data.append(static_cast<char*>(contents), real_size);
    return real_size;
}