# docker build -t refract-relay tools/refract-relay && docker run -d --restart unless-stopped -p 27101:27101/udp refract-relay
FROM debian:12-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential cmake ninja-build git ca-certificates \
    && rm -rf /var/lib/apt/lists/*
COPY . /src
RUN cmake -S /src -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build /build

FROM debian:12-slim
COPY --from=build /build/refract-relay /usr/local/bin/refract-relay
EXPOSE 27101/udp
USER nobody
ENTRYPOINT ["refract-relay", "--port", "27101"]
