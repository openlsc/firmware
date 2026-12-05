FROM docker.io/library/ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    squashfs-tools parted dosfstools fdisk util-linux gdb-multiarch qemu-user libxml2-utils ffmpeg \
    binutils file bzip2 xz-utils openssl openssh-client python3 make \
    curl ca-certificates git gcc libc6-dev shellcheck lz4 cpio && rm -rf /var/lib/apt/lists/*
RUN git config --global --add safe.directory '*'
WORKDIR /src
