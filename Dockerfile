FROM ubuntu:24.04@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    g++=4:13.2.0-7ubuntu1 \
    cmake=3.28.3-1build7 \
    make=4.3-4.1build2 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY CMakeLists.txt Makefile ./
COPY config/ ./config/
COPY src/ ./src/
COPY tests/ ./tests/
COPY results/.gitkeep ./results/.gitkeep

RUN make build && make test

CMD ["make", "run"]
