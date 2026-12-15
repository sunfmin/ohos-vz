FROM debian:trixie
RUN apt-get update && apt-get install -y --no-install-recommends \
    git ca-certificates build-essential bc bison flex libssl-dev libelf-dev \
    cpio python3 kmod busybox-static && rm -rf /var/lib/apt/lists/*
