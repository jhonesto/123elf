# Stage 1: Build 123elf on linux/amd64 (fast under Rosetta 2 on Apple Silicon)
FROM --platform=linux/amd64 debian:bookworm AS builder

ENV DEBIAN_FRONTEND=noninteractive
ENV TERM=xterm-256color

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    gcc-multilib \
    lib32ncurses-dev \
    libncurses-dev \
    ncurses-term \
    cpio \
    tar \
    gzip \
    wget \
    xz-utils \
    ca-certificates \
    bison \
    flex \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . /src/

# Place the 5 Lotus 1-2-3 UNIX floppy images where extract.sh expects them
RUN cp /src/imagens/123UNIX*.IMG /src/

# Build binutils with coff-i386 support, extract original media, build and install 123
RUN ./binutils.sh \
    && ./extract.sh \
    && make \
    && make install prefix=/usr/local

# Stage 2: Minimal linux/386 runtime image (runs on Apple Silicon via OrbStack QEMU)
FROM --platform=linux/386 debian:bookworm-slim AS runtime

ENV DEBIAN_FRONTEND=noninteractive
ENV TERM=xterm-256color

RUN apt-get update && apt-get install -y --no-install-recommends \
    libncurses6 \
    libtinfo6 \
    ncurses-term \
    && rm -rf /var/lib/apt/lists/*

COPY --from=builder /usr/local/bin/123 /usr/local/bin/123
COPY --from=builder /usr/local/share/lotus /usr/local/share/lotus
COPY --from=builder /usr/local/share/man/man1/123.1 /usr/local/share/man/man1/123.1

WORKDIR /work
ENTRYPOINT ["/usr/local/bin/123"]
