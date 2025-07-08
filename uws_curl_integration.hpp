#pragma once

#include <uWebSockets/Loop.h>
#include <curl/curl.h>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <string>
#include <memory>
#include <chrono>
#include <vector>
#include <atomic>
#include <iostream>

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

struct SocketState {
    curl_socket_t fd;
    int events;  // CURL_POLL_IN, CURL_POLL_OUT, etc.
    bool needs_processing;
    
    SocketState(curl_socket_t socket_fd = -1, int ev = 0) 
        : fd(socket_fd), events(ev), needs_processing(false) {}
};

class UWSCurlIntegration {
private:
    uWS::Loop* uws_loop;
    CURLM* multi_handle;
    std::atomic<bool> initialized{false};
    
    // Socket management for curl integration
    std::unordered_map<curl_socket_t, SocketState> sockets;
    std::unordered_set<curl_socket_t> pending_socket_actions;
    
    // Timer management
    std::chrono::steady_clock::time_point next_timeout;
    bool has_timeout = false;
    bool timer_expired = false;
    
    // Request management
    std::unordered_map<CURL*, std::unique_ptr<HttpRequest>> active_requests;
    
    // Integration key for pre/post handlers
    static inline void* INTEGRATION_KEY = (void*)0x12345678;
    
public:
    UWSCurlIntegration(uWS::Loop* loop) : uws_loop(loop), multi_handle(nullptr) {
        if (!uws_loop) {
            throw std::runtime_error("uWS::Loop cannot be null");
        }
        initialize();
    }
    
    ~UWSCurlIntegration() {
        cleanup();
    }
    
    // Main interface for making HTTP requests
    void add_request(const std::string& url, 
                     const std::string& method = "GET",
                     const std::string& request_body = "",
                     const std::string& content_type = "application/json",
                     const std::unordered_map<std::string, std::string>& headers = {},
                     std::function<void(const std::string&, long, bool, const std::string&)> callback = nullptr,
                     int timeout_seconds = 30) {
        
        if (!initialized.load()) {
            if (callback) {
                callback("", 0, false, "Integration not initialized");
            }
            return;
        }
        
        auto request = std::make_unique<HttpRequest>();
        request->url = url;
        request->method = method;
        request->request_body = request_body;
        request->content_type = content_type;
        request->headers = headers;
        request->callback = callback;
        request->timeout_seconds = timeout_seconds;
        
        // Configure curl handle
        setup_curl_handle(request.get());
        
        // Add to multi handle
        CURLMcode mcode = curl_multi_add_handle(multi_handle, request->easy_handle);
        if (mcode != CURLM_OK) {
            if (callback) {
                callback("", 0, false, "Failed to add request to multi handle: " + std::string(curl_multi_strerror(mcode)));
            }
            return;
        }
        
        // Store the request
        active_requests[request->easy_handle] = std::move(request);
        
        // Kickstart curl processing
        int running_handles;
        curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
    }
    
    // Convenience methods for different HTTP methods
    void get(const std::string& url, 
             std::function<void(const std::string&, long, bool, const std::string&)> callback,
             int timeout_seconds = 30) {
        add_request(url, "GET", "", "application/json", {}, callback, timeout_seconds);
    }
    
    void post(const std::string& url,
              const std::string& request_body,
              std::function<void(const std::string&, long, bool, const std::string&)> callback,
              const std::string& content_type = "application/json",
              int timeout_seconds = 30) {
        add_request(url, "POST", request_body, content_type, {}, callback, timeout_seconds);
    }
    
    void put(const std::string& url,
             const std::string& request_body,
             std::function<void(const std::string&, long, bool, const std::string&)> callback,
             const std::string& content_type = "application/json",
             int timeout_seconds = 30) {
        add_request(url, "PUT", request_body, content_type, {}, callback, timeout_seconds);
    }
    
    void del(const std::string& url,
             std::function<void(const std::string&, long, bool, const std::string&)> callback,
             int timeout_seconds = 30) {
        add_request(url, "DELETE", "", "application/json", {}, callback, timeout_seconds);
    }
    
    // Get statistics
    size_t get_active_requests_count() const {
        return active_requests.size();
    }
    
    bool is_initialized() const {
        return initialized.load();
    }

private:
    void initialize() {
        // Initialize curl
        curl_global_init(CURL_GLOBAL_DEFAULT);
        
        // Create multi handle
        multi_handle = curl_multi_init();
        if (!multi_handle) {
            throw std::runtime_error("Failed to create curl multi handle");
        }
        
        // Set up curl callbacks
        setup_curl_callbacks();
        
        // Install pre/post handlers with uWebSockets event loop
        install_event_handlers();
        
        initialized.store(true);
    }
    
    void cleanup() {
        if (!initialized.load()) return;
        
        // Remove handlers from uWebSockets loop
        uws_loop->removePreHandler(INTEGRATION_KEY);
        uws_loop->removePostHandler(INTEGRATION_KEY);
        
        // Clean up active requests
        for (auto& [easy_handle, request] : active_requests) {
            curl_multi_remove_handle(multi_handle, easy_handle);
            curl_easy_cleanup(easy_handle);
        }
        active_requests.clear();
        
        // Clean up multi handle
        if (multi_handle) {
            curl_multi_cleanup(multi_handle);
            multi_handle = nullptr;
        }
        
        // Clean up global curl
        curl_global_cleanup();
        
        initialized.store(false);
    }
    
    void setup_curl_callbacks() {
        // Socket callback - called when curl needs to add/remove/modify sockets
        curl_multi_setopt(multi_handle, CURLMOPT_SOCKETFUNCTION, socket_callback);
        curl_multi_setopt(multi_handle, CURLMOPT_SOCKETDATA, this);
        
        // Timer callback - called when curl needs to set/cancel timers
        curl_multi_setopt(multi_handle, CURLMOPT_TIMERFUNCTION, timer_callback);
        curl_multi_setopt(multi_handle, CURLMOPT_TIMERDATA, this);
    }
    
    void install_event_handlers() {
        // Pre-handler: Process socket activity and timer events
        uws_loop->addPreHandler(INTEGRATION_KEY, [this](uWS::Loop*) {
            this->process_curl_events();
        });
        
        // Post-handler: Check for completed transfers
        uws_loop->addPostHandler(INTEGRATION_KEY, [this](uWS::Loop*) {
            this->check_completed_transfers();
        });
    }
    
    void process_curl_events() {
        if (!initialized.load()) return;
        
        int running_handles;
        
        // AGGRESSIVE APPROACH: Always call curl_multi_perform when we have active requests
        // This drives the transfers forward much more aggressively
        if (!active_requests.empty()) {
            curl_multi_perform(multi_handle, &running_handles);
        }
        
        // Process timer expiration
        if (timer_expired) {
            timer_expired = false;
            curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
        }
        
        // Process socket activities with aggressive simulation
        if (!pending_socket_actions.empty()) {
            for (curl_socket_t sockfd : pending_socket_actions) {
                auto it = sockets.find(sockfd);
                if (it != sockets.end()) {
                    // Aggressively mark sockets as ready
                    it->second.needs_processing = true;
                    
                    int action = 0;
                    if (it->second.events & CURL_POLL_IN) action |= CURL_CSELECT_IN;
                    if (it->second.events & CURL_POLL_OUT) action |= CURL_CSELECT_OUT;
                    if (it->second.events & CURL_POLL_INOUT) action |= CURL_CSELECT_IN | CURL_CSELECT_OUT;
                    
                    curl_multi_socket_action(multi_handle, sockfd, action, &running_handles);
                    it->second.needs_processing = false;
                }
            }
            pending_socket_actions.clear();
        }
        
        // Check timeout
        if (has_timeout && std::chrono::steady_clock::now() >= next_timeout) {
            has_timeout = false;
            curl_multi_socket_action(multi_handle, CURL_SOCKET_TIMEOUT, 0, &running_handles);
        }
        
        // Additional aggressive processing: trigger socket actions for all active sockets
        for (auto& [sockfd, socket_state] : sockets) {
            if (!socket_state.needs_processing) {
                int action = 0;
                if (socket_state.events & CURL_POLL_IN) action |= CURL_CSELECT_IN;
                if (socket_state.events & CURL_POLL_OUT) action |= CURL_CSELECT_OUT;
                if (socket_state.events & CURL_POLL_INOUT) action |= CURL_CSELECT_IN | CURL_CSELECT_OUT;
                
                if (action != 0) {
                    curl_multi_socket_action(multi_handle, sockfd, action, &running_handles);
                }
            }
        }
    }
    
    void check_completed_transfers() {
        if (!initialized.load()) return;
        
        CURLMsg* msg;
        int msgs_left;
        
        while ((msg = curl_multi_info_read(multi_handle, &msgs_left))) {
            if (msg->msg == CURLMSG_DONE) {
                CURL* easy_handle = msg->easy_handle;
                CURLcode result = msg->data.result;
                
                auto it = active_requests.find(easy_handle);
                if (it != active_requests.end()) {
                    std::unique_ptr<HttpRequest> request = std::move(it->second);
                    active_requests.erase(it);
                    
                    // Remove from multi handle
                    curl_multi_remove_handle(multi_handle, easy_handle);
                    
                    // Get response details
                    long http_code = 0;
                    curl_easy_getinfo(easy_handle, CURLINFO_RESPONSE_CODE, &http_code);
                    
                    bool success = (result == CURLE_OK);
                    std::string error = success ? "" : curl_easy_strerror(result);
                    
                    // Call the callback
                    if (request->callback) {
                        request->callback(request->response_data, http_code, success, error);
                    }
                    
                    // Clean up
                    curl_easy_cleanup(easy_handle);
                }
            }
        }
    }
    
    void setup_curl_handle(HttpRequest* request) {
        request->easy_handle = curl_easy_init();
        if (!request->easy_handle) {
            throw std::runtime_error("Failed to create curl easy handle");
        }
        
        // Basic options
        curl_easy_setopt(request->easy_handle, CURLOPT_URL, request->url.c_str());
        curl_easy_setopt(request->easy_handle, CURLOPT_TIMEOUT, request->timeout_seconds);
        curl_easy_setopt(request->easy_handle, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(request->easy_handle, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(request->easy_handle, CURLOPT_USERAGENT, "uWebSockets-libcurl-integration/1.0");
        
        // SSL options
        curl_easy_setopt(request->easy_handle, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(request->easy_handle, CURLOPT_SSL_VERIFYHOST, 2L);
        
        // CRITICAL: Disable Expect: 100-continue to avoid 10-second delays
        curl_easy_setopt(request->easy_handle, CURLOPT_EXPECT_100_TIMEOUT_MS, 0L);
        
        // Write callback for response data
        curl_easy_setopt(request->easy_handle, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(request->easy_handle, CURLOPT_WRITEDATA, request);
        
        // Set HTTP method
        if (request->method == "POST") {
            curl_easy_setopt(request->easy_handle, CURLOPT_POST, 1L);
            if (!request->request_body.empty()) {
                curl_easy_setopt(request->easy_handle, CURLOPT_POSTFIELDS, request->request_body.c_str());
                curl_easy_setopt(request->easy_handle, CURLOPT_POSTFIELDSIZE, request->request_body.length());
            }
        } else if (request->method == "PUT") {
            curl_easy_setopt(request->easy_handle, CURLOPT_CUSTOMREQUEST, "PUT");
            if (!request->request_body.empty()) {
                curl_easy_setopt(request->easy_handle, CURLOPT_POSTFIELDS, request->request_body.c_str());
                curl_easy_setopt(request->easy_handle, CURLOPT_POSTFIELDSIZE, request->request_body.length());
            }
        } else if (request->method == "DELETE") {
            curl_easy_setopt(request->easy_handle, CURLOPT_CUSTOMREQUEST, "DELETE");
        }
        
        // Set headers
        struct curl_slist* headers_list = nullptr;
        
        // CRITICAL: Explicitly disable Expect: 100-continue header
        headers_list = curl_slist_append(headers_list, "Expect:");
        
        if (!request->content_type.empty()) {
            std::string content_type_header = "Content-Type: " + request->content_type;
            headers_list = curl_slist_append(headers_list, content_type_header.c_str());
        }
        
        for (const auto& [key, value] : request->headers) {
            std::string header = key + ": " + value;
            headers_list = curl_slist_append(headers_list, header.c_str());
        }
        
        if (headers_list) {
            curl_easy_setopt(request->easy_handle, CURLOPT_HTTPHEADER, headers_list);
        }
    }
    
    // Static callback functions required by libcurl
    static int socket_callback(CURL*, curl_socket_t s, int what, void* userp, void*) {
        UWSCurlIntegration* integration = static_cast<UWSCurlIntegration*>(userp);
        return integration->handle_socket_callback(s, what);
    }
    
    static int timer_callback(CURLM*, long timeout_ms, void* userp) {
        UWSCurlIntegration* integration = static_cast<UWSCurlIntegration*>(userp);
        return integration->handle_timer_callback(timeout_ms);
    }
    
    static size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
        HttpRequest* request = static_cast<HttpRequest*>(userp);
        size_t real_size = size * nmemb;
        request->response_data.append(static_cast<char*>(contents), real_size);
        return real_size;
    }
    
    int handle_socket_callback(curl_socket_t s, int what) {
        switch (what) {
        case CURL_POLL_REMOVE:
            sockets.erase(s);
            pending_socket_actions.erase(s);
            break;
        case CURL_POLL_IN:
        case CURL_POLL_OUT:
        case CURL_POLL_INOUT:
            sockets[s] = SocketState(s, what);
            sockets[s].needs_processing = true;
            pending_socket_actions.insert(s);
            break;
        }
        return 0;
    }
    
    int handle_timer_callback(long timeout_ms) {
        if (timeout_ms >= 0) {
            next_timeout = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            has_timeout = true;
        } else {
            has_timeout = false;
        }
        
        // Set flag to process timer on next pre-handler iteration
        if (timeout_ms == 0) {
            timer_expired = true;
        }
        
        return 0;
    }
};