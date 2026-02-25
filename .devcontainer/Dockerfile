# Rocky Linux 9 Development Container for C++/CMake/gRPC
FROM rockylinux:9

# Install system packages
RUN dnf -y update && \
    dnf -y install epel-release && \
    dnf config-manager --set-enabled crb && \
    dnf -y groupinstall "Development Tools" && \
    dnf -y install \
    gcc \
    gcc-c++ \
    cmake \
    make \
    ninja-build \
    git \
    gdb \
    which \
    sudo \
    openssl-devel \
    zlib-devel \
    && dnf clean all

# Build gRPC + Protobuf from source (cached in Docker layer)
# This takes ~15 min first time but is cached thereafter
RUN cd /tmp && \
    git clone --recurse-submodules -b v1.62.0 --depth 1 --shallow-submodules \
    https://github.com/grpc/grpc && \
    cd grpc && \
    mkdir -p cmake/build && cd cmake/build && \
    cmake -DgRPC_INSTALL=ON \
    -DgRPC_BUILD_TESTS=OFF \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr/local \
    -G Ninja \
    ../.. && \
    ninja -j$(nproc) && \
    ninja install && \
    cd /tmp && rm -rf grpc && \
    ldconfig

# Create non-root dev user
ARG USERNAME=dev
ARG USER_UID=1000
ARG USER_GID=${USER_UID}

RUN groupadd --gid ${USER_GID} ${USERNAME} \
    && useradd --uid ${USER_UID} --gid ${USER_GID} -m ${USERNAME} \
    && echo "${USERNAME} ALL=(ALL) NOPASSWD:ALL" >> /etc/sudoers

USER ${USERNAME}
WORKDIR /workspace

CMD ["/bin/bash"]
