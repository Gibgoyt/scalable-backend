cmake_minimum_required(VERSION 3.10)
project(uWebSocketsRedisAPI)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Match your optimized build flags for ABI compatibility
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -march=skylake -mtune=skylake -O3 -flto=auto -DREDIS_PLUS_PLUS_USE_TLS")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -march=skylake -mtune=skylake -O3 -flto=auto")

# System-wide uWebSockets installation paths
set(UWS_INCLUDE_DIR "/usr/local/include/uws")
set(UWS_LIB_DIR "/usr/local/lib/uws")

# Redis++ TLS installation paths (from redis++/tls/Makefile)
set(REDIS_PLUS_PLUS_INCLUDE "/usr/local/include/redis/client/redis++")
set(REDIS_PLUS_PLUS_LIB "/usr/local/lib/redis/client/redis++")
set(HIREDIS_INCLUDE "/usr/local/include/redis/client/hiredis")
set(HIREDIS_LIB "/usr/local/lib/redis/client/hiredis")

# Verify uWebSockets installation
if(NOT EXISTS "${UWS_INCLUDE_DIR}/uWebSockets/App.h")
    message(FATAL_ERROR "uWebSockets headers not found. Run install.sh first.")
endif()

if(NOT EXISTS "${UWS_INCLUDE_DIR}/uSockets/libusockets.h")
    message(FATAL_ERROR "libusockets.h not found. Run the fixed install.sh.")
endif()

if(NOT EXISTS "${UWS_LIB_DIR}/uSockets.a")
    message(FATAL_ERROR "uSockets library not found. Run install.sh first.")
endif()

# Verify Redis++ TLS installation
if(NOT EXISTS "${REDIS_PLUS_PLUS_INCLUDE}/sw/redis++/redis++.h")
    message(FATAL_ERROR "Redis++ headers not found at ${REDIS_PLUS_PLUS_INCLUDE}/sw/redis++/redis++.h")
endif()

if(NOT EXISTS "${REDIS_PLUS_PLUS_LIB}/libredis++.a")
    if(NOT EXISTS "${REDIS_PLUS_PLUS_LIB}/libredis++.so")
        message(FATAL_ERROR "Redis++ library not found at ${REDIS_PLUS_PLUS_LIB}")
    endif()
endif()

# Include directories
include_directories(${UWS_INCLUDE_DIR})
include_directories(${UWS_INCLUDE_DIR}/uSockets)
include_directories(${REDIS_PLUS_PLUS_INCLUDE})
include_directories(${HIREDIS_INCLUDE})

# nlohmann/json (using symlink path)
include_directories(/usr/local/include)

# jwt-cpp
find_package(jwt-cpp REQUIRED)
include_directories(/usr/local/include)

# Link directories for Redis++ libraries
link_directories(${REDIS_PLUS_PLUS_LIB})
link_directories(${HIREDIS_LIB})

# Create executable
add_executable(api main.cpp)

# Link libraries in correct order (based on working redis++ tls makefile)
target_link_libraries(api
    # uWebSockets libraries
    ${UWS_LIB_DIR}/uSockets.a
    ${UWS_LIB_DIR}/boringssl/libssl.a
    ${UWS_LIB_DIR}/boringssl/libcrypto.a
    
    # Redis++ TLS libraries (exact order from working makefile)
    redis++
    hiredis_ssl
    hiredis
    
    # jwt-cpp
    jwt-cpp::jwt-cpp
    
    # System libraries
    ssl
    crypto
    pthread
    z
    curl
)

# Optional: Add debug info in Debug builds
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g -O0")

message(STATUS "✅ uWebSockets include: ${UWS_INCLUDE_DIR}")
message(STATUS "✅ uWebSockets lib: ${UWS_LIB_DIR}")
message(STATUS "✅ Redis++ include: ${REDIS_PLUS_PLUS_INCLUDE}")
message(STATUS "✅ Redis++ lib: ${REDIS_PLUS_PLUS_LIB}")
message(STATUS "✅ Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "✅ TLS Support: Enabled (Redis++ TLS + uWebSockets SSL)")