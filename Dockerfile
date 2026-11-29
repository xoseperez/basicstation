FROM ubuntu:24.04

ENV container=docker TERM=xterm LANG=C.UTF-8 LC_ALL=C.UTF-8
ENV DEBIAN_FRONTEND=noninteractive

# Build tools, and what the regression tests call: killall (psmisc), ps
# (procps), nc, curl, lcov/genhtml for coverage, openssl for the test PKI.
# ca-certificates lets the build clone mbedTLS and the HAL over HTTPS.
RUN apt-get update -q > /dev/null && \
        apt-get install --no-install-recommends -yq \
        sudo git ca-certificates build-essential lcov curl netcat-openbsd psmisc procps openssl \
        python3 python3-venv \
        > /dev/null && \
        apt-get clean -q && rm -rf /var/lib/apt/lists/*

# Non-privileged user with UID 1000, so a checkout mounted from the host stays
# writable. The 24.04 image already has a user "ubuntu" with that UID.
RUN userdel -r ubuntu && \
        useradd --no-log-init --home-dir /home/nonprivuser --create-home --shell /bin/bash -u 1000 \
        -G sudo nonprivuser && \
        echo "nonprivuser ALL=(ALL) NOPASSWD:ALL" >> /etc/sudoers
USER nonprivuser
WORKDIR /home/nonprivuser

# The tests' Python packages, pinned, in a virtual environment: Ubuntu 24.04
# refuses system-wide pip installs (PEP 668). The venv comes first on PATH, so
# the tests' "python" is its interpreter.
COPY --chown=nonprivuser pysys/requirements.txt /home/nonprivuser/requirements.txt
RUN python3 -m venv /home/nonprivuser/venv && \
        /home/nonprivuser/venv/bin/pip install --no-cache-dir -q -r /home/nonprivuser/requirements.txt
ENV PATH=/home/nonprivuser/venv/bin:$PATH
