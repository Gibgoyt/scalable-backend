#!/usr/bin/bash

# 1. Generate certificates for system deployment
sudo /usr/local/bin/redis-gen-certs.sh

# 2. Create redis user and directories
sudo useradd -r -s /bin/false -d /var/lib/redis redis
sudo mkdir -p /var/lib/redis /var/log/redis /etc/redis
sudo chown redis:redis /var/lib/redis /var/log/redis

# 3. Copy configuration
sudo cp /etc/redis/redis.conf /etc/redis/redis.conf

# 4. Enable and start service
sudo systemctl daemon-reload
sudo systemctl enable redis-server
sudo systemctl start redis-server

# 5. Connect with TLS
/usr/local/bin/redis/server/redis-cli --tls --cacert /etc/ssl/redis/ca.crt
