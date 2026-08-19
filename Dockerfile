FROM ubuntu:24.04 AS build

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .
RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=OFF \
        -DAURORA_WARNINGS_AS_ERRORS=ON \
    && cmake --build build

FROM ubuntu:24.04 AS runtime

RUN groupadd --system aurora \
    && useradd --system --gid aurora --home-dir /app --shell /usr/sbin/nologin aurora

WORKDIR /app
COPY --from=build --chown=aurora:aurora /src/build/aurora_httpd_c /usr/local/bin/aurora_httpd_c
COPY --chown=aurora:aurora public ./public

USER aurora
EXPOSE 8080
ENTRYPOINT ["aurora_httpd_c"]
CMD ["--port", "8080", "--root", "/app/public", "--workers", "4", "--quiet"]
