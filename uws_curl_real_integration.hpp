#pragma once

#include <uWebSockets/Loop.h>
#include <libusockets.h>
#include <curl/curl.h>
#include <unordered_map>
#include <functional>
#include <string>
#include <memory>
#include <atomic>
#include <iostream>

// Forward declarations
struct CurlContext;
struct TimerContext;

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

struct CurlContext {
    curl_socket_t sockfd;
    CURL* easy_handle;
    struct us_poll_t* poll;
    class RealUWSCurlIntegration* integration;
    
    CurlContext(curl_socket_t fd, CURL* easy, class RealUWSCurlIntegration* integ) 
        : sockfd(fd), easy_handle(easy), poll(nullptr), integration(integ) {}
};

struct TimerContext {
    class RealUWSCurlIntegration* integration;
    struct us_timer_t* timer;
    
    TimerContext(class RealUWSCurlIntegration* integ) : integration(integ), timer(nullptr) {}
};

class RealUWSCurlIntegration {
private:
    uWS::Loop* uws_loop;
    struct us_loop_t* us_loop;
    CURLM* multi_handle;
    std::atomic<bool> initialized{false};
    
    // Socket and timer management
    std::unordered_map<curl_socket_t, std::unique_ptr<CurlContext>> socket_contexts;
    std::unique_ptr<TimerContext> timer_context;
    
    // Request management
    std::unordered_map<CURL*, std::unique_ptr<HttpRequest>> active_requests;
    
    static inline void* INTEGRATION_KEY = (void*)0x87654321;
    
public:
    RealUWSCurlIntegration(uWS::Loop* loop) : uws_loop(loop), multi_handle(nullptr) {
        if (!uws_loop) {
            throw std::runtime_error("uWS::Loop cannot be null");
        }
        
        // Get the underlying us_loop_t
        us_loop = (struct us_loop_t*)uws_loop;
        initialize();
    }
    
    ~RealUWSCurlIntegration() {
        cleanup();
    }
    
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
        
        // Set up curl callbacks for real socket integration
        setup_curl_callbacks();
        
        // Create timer context
        timer_context = std::make_unique<TimerContext>(this);
        timer_context->timer = us_create_timer(us_loop, 0, sizeof(TimerContext*));
        TimerContext* timer_ptr = timer_context.get();
        memcpy(us_timer_ext(timer_context->timer), &timer_ptr, sizeof(TimerContext*));
        
        // Install post handler for checking completed transfers
        uws_loop->addPostHandler(INTEGRATION_KEY, [this](uWS::Loop*) {
            this->check_completed_transfers();
        });
        
        initialized.store(true);
    }
    
    void cleanup() {
        if (!initialized.load()) return;
        
        // Remove handler from uWebSockets loop
        uws_loop->removePostHandler(INTEGRATION_KEY);
        
        // Clean up timer
        if (timer_context && timer_context->timer) {
            us_timer_close(timer_context->timer, us_loop);
        }
        timer_context.reset();
        
        // Clean up sockets
        for (auto& [sockfd, context] : socket_contexts) {
            if (context->poll) {
                us_poll_stop(context->poll, us_loop);
                us_poll_free(context->poll, us_loop);
            }
        }
        socket_contexts.clear();
        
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
        
        curl_global_cleanup();
        initialized.store(false);
    }
    
    void setup_curl_callbacks() {
        // Real socket callback - integrates with us_poll_t
        curl_multi_setopt(multi_handle, CURLMOPT_SOCKETFUNCTION, socket_callback);
        curl_multi_setopt(multi_handle, CURLMOPT_SOCKETDATA, this);
        
        // Real timer callback - integrates with us_timer_t
        curl_multi_setopt(multi_handle, CURLMOPT_TIMERFUNCTION, timer_callback);
        curl_multi_setopt(multi_handle, CURLMOPT_TIMERDATA, this);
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
        curl_easy_setopt(request->easy_handle, CURLOPT_USERAGENT, "uWebSockets-Real-Integration/1.0");
        
        // SSL options
        curl_easy_setopt(request->easy_handle, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(request->easy_handle, CURLOPT_SSL_VERIFYHOST, 2L);
        
        // Disable Expect: 100-continue to avoid the timeout issue you mentioned
        struct curl_slist* headers_list = nullptr;
        headers_list = curl_slist_append(headers_list, "Expect:");
        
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
            curl_easy_setopt(request->easy_handle, CURLOPT_HTTPHEADER, headers_list);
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
    
    // Real socket integration using us_poll_t
    static int socket_callback(CURL*, curl_socket_t s, int what, void* userp, void* socketp) {
        RealUWSCurlIntegration* integration = static_cast<RealUWSCurlIntegration*>(userp);
        CurlContext* context = static_cast<CurlContext*>(socketp);
        
        if (what == CURL_POLL_REMOVE) {
            if (context && context->poll) {
                us_poll_stop(context->poll, integration->us_loop);
                us_poll_free(context->poll, integration->us_loop);
                integration->socket_contexts.erase(s);
                curl_multi_assign(integration->multi_handle, s, nullptr);
            }
        } else {
            if (!context) {
                // Create new context for this socket
                auto new_context = std::make_unique<CurlContext>(s, nullptr, integration);
                context = new_context.get();
                integration->socket_contexts[s] = std::move(new_context);
                
                // Create us_poll_t for this socket
                context->poll = us_create_poll(integration->us_loop, 0, sizeof(CurlContext*));
                us_poll_init(context->poll, s, integration->us_loop);
                
                // Store context pointer in poll's ext data
                CurlContext* context_ptr = context;
                memcpy(us_poll_ext(context->poll), &context_ptr, sizeof(CurlContext*));
                
                // Assign context to curl
                curl_multi_assign(integration->multi_handle, s, context);
            }
            
            // Set up event monitoring
            int events = 0;
            if (what & CURL_POLL_IN) events |= LIBUS_SOCKET_READABLE;
            if (what & CURL_POLL_OUT) events |= LIBUS_SOCKET_WRITABLE;
            
            us_poll_start(context->poll, integration->us_loop, events, 
                [](struct us_poll_t* poll, int error, int events) {
                    if (error) return;
                    
                    CurlContext* context;
                    memcpy(&context, us_poll_ext(poll), sizeof(CurlContext*));
                    
                    int action = 0;
                    if (events & LIBUS_SOCKET_READABLE) action |= CURL_CSELECT_IN;
                    if (events & LIBUS_SOCKET_WRITABLE) action |= CURL_CSELECT_OUT;
                    if (events & LIBUS_SOCKET_ERROR) action |= CURL_CSELECT_ERR;
                    
                    int running_handles;
                    curl_multi_socket_action(context->integration->multi_handle, 
                                           context->sockfd, action, &running_handles);
                });
        }
        
        return 0;
    }
    
    // Real timer integration using us_timer_t
    static int timer_callback(CURLM*, long timeout_ms, void* userp) {
        RealUWSCurlIntegration* integration = static_cast<RealUWSCurlIntegration*>(userp);
        
        if (timeout_ms < 0) {
            // Cancel timer
            if (integration->timer_context && integration->timer_context->timer) {
                us_timer_close(integration->timer_context->timer, integration->us_loop);
                integration->timer_context->timer = nullptr;
            }
        } else {
            // Set timer
            if (integration->timer_context && integration->timer_context->timer) {
                us_timer_set(integration->timer_context->timer, integration->us_loop,
                    [](struct us_timer_t* timer) {
                        TimerContext* timer_context;
                        memcpy(&timer_context, us_timer_ext(timer), sizeof(TimerContext*));
                        
                        int running_handles;
                        curl_multi_socket_action(timer_context->integration->multi_handle, 
                                               CURL_SOCKET_TIMEOUT, 0, &running_handles);
                    }, timeout_ms, 0);
            }
        }
        
        return 0;
    }
    
    static size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
        HttpRequest* request = static_cast<HttpRequest*>(userp);
        size_t real_size = size * nmemb;
        request->response_data.append(static_cast<char*>(contents), real_size);
        return real_size;
    }
};