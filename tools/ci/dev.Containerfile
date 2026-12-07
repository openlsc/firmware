FROM docker.io/library/ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    squashfs-tools parted dosfstools fdisk util-linux gdb-multiarch qemu-user libxml2-utils ffmpeg \
    binutils file bzip2 xz-utils openssl openssh-client python3 make \
    curl ca-certificates git gcc libc6-dev lz4 cpio mtools && rm -rf /var/lib/apt/lists/*
# mtools (mformat, mcopy): installer/build-card.py --image, which installer/make-card.sh runs in this image.
# shellcheck 0.11.0 from the official release, sha256-pinned: the same version as CI (.github/workflows/ci.yml); the
# Ubuntu package is 0.9.0 and misses findings CI reports.
RUN set -eu; \
    case "$(uname -m)" in \
        x86_64) a=x86_64; s=8c3be12b05d5c177a04c29e3c78ce89ac86f1595681cab149b65b97c4e227198 ;; \
        aarch64) a=aarch64; s=12b331c1d2db6b9eb13cfca64306b1b157a86eb69db83023e261eaa7e7c14588 ;; \
        *) echo "no pinned shellcheck for $(uname -m)" >&2; exit 1 ;; \
    esac; \
    curl -fsSL --retry 3 -o /tmp/sc.tar.xz "https://github.com/koalaman/shellcheck/releases/download/v0.11.0/shellcheck-v0.11.0.linux.$a.tar.xz"; \
    echo "$s  /tmp/sc.tar.xz" | sha256sum -c -; \
    tar -xJf /tmp/sc.tar.xz -C /tmp; install -m 0755 "/tmp/shellcheck-v0.11.0/shellcheck" /usr/local/bin/shellcheck; \
    rm -rf /tmp/sc.tar.xz /tmp/shellcheck-v0.11.0; shellcheck --version
RUN git config --global --add safe.directory '*'
WORKDIR /src
