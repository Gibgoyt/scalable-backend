#!/usr/bin/bash
# Redis Certificate Setup Script for systemd
# Ensures certificates are deployed before Redis starts

set -e

CERTS_SOURCE_DIR="$PWD/certs"
CERTS_TARGET_DIR="/etc/ssl/redis"
REDIS_USER="redis"
REDIS_GROUP="redis"

# Create redis user/group if they don't exist
if ! id "$REDIS_USER" &>/dev/null; then
    useradd -r -s /bin/false -d /var/lib/redis "$REDIS_USER"
fi

# Create target directory
mkdir -p "$CERTS_TARGET_DIR"

# Copy certificates if source exists
if [ -d "$CERTS_SOURCE_DIR" ]; then
    cp "$CERTS_SOURCE_DIR"/*.crt "$CERTS_TARGET_DIR/"
    cp "$CERTS_SOURCE_DIR"/*.key "$CERTS_TARGET_DIR/"

    # Set proper permissions
    chown -R root:$REDIS_GROUP "$CERTS_TARGET_DIR"
    chmod 750 "$CERTS_TARGET_DIR"
    chmod 640 "$CERTS_TARGET_DIR"/*.crt
    chmod 640 "$CERTS_TARGET_DIR"/*.key
else
    echo "Warning: Certificate source directory not found: $CERTS_SOURCE_DIR"
    echo "Please run certificate generation first"
    exit 1
fi

# Create Redis data directory
mkdir -p /var/lib/redis
chown $REDIS_USER:$REDIS_GROUP /var/lib/redis
chmod 750 /var/lib/redis

