FROM ubuntu:24.04

RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ca-certificates curl gcc libc6-dev gcc-arm-linux-gnueabihf \
      libc6-dev-armhf-cross gosu make python3 python3-venv qemu-user && \
    python3 -m venv /opt/ub820-venv && \
    /opt/ub820-venv/bin/python -m pip install \
      pyelftools capstone keystone-engine && \
    mkdir -p /home/ub820/.cache/ub820-flac && \
    apt-get clean

ENV HOME=/home/ub820
ENV PATH=/opt/ub820-venv/bin:$PATH
WORKDIR /workspace
CMD ["/bin/sh", "/workspace/docker/build.sh"]
