FROM ubuntu:24.04 AS build

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    ninja-build \
    pkg-config \
    ca-certificates \
    qt6-base-dev \
    libqt6core5compat6-dev \
    libsqlite3-dev \
    libssl-dev \
    zlib1g-dev \
    libpq-dev \
    libmariadb-dev \
    libssh2-1-dev && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN cmake -S . -B /build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF \
    -DQUESAIL_BUILD_TESTS=OFF \
    -DQUESAIL_WITH_ORACLE=OFF \
    -DQUESAIL_WITH_NEBULA=OFF \
    -DQUESAIL_WITH_SERVICEBUS_AMQP=OFF && \
    cmake --build /build --parallel "$(nproc)" --target quesail-cli

FROM ubuntu:24.04

LABEL org.opencontainers.image.source="https://github.com/duhbbx/Quesail" \
      org.opencontainers.image.description="Quesail self-hosted Web Workbench server" \
      org.opencontainers.image.licenses="Apache-2.0"

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    ca-certificates \
    libqt6core6t64 \
    libqt6network6t64 \
    libqt6core5compat6 \
    libsqlite3-0 \
    libssl3t64 \
    zlib1g \
    libpq5 \
    libmariadb3 \
    libssh2-1 && \
    rm -rf /var/lib/apt/lists/*

RUN groupadd --system --gid 10001 quesail && \
    useradd --system --uid 10001 --gid quesail --home-dir /var/lib/quesail --create-home quesail

COPY --from=build /build/quesail-cli /usr/local/bin/quesail-cli
COPY LICENSE NOTICE /usr/share/doc/quesail/

RUN mkdir -p /var/lib/quesail && chown -R quesail:quesail /var/lib/quesail

USER quesail:quesail
WORKDIR /var/lib/quesail
ENV QUESAIL_DATA_DIR=/var/lib/quesail

EXPOSE 8420

ENTRYPOINT ["/usr/local/bin/quesail-cli"]
CMD ["web", "--bind", "0.0.0.0", "--port", "8420"]
