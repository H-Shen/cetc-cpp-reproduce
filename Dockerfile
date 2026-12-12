# Pinned build environments for the CETC reproduction. Built only by `./scripts/cetc.sh provision`;
# every other command runs these images with --network none, a read-only root filesystem and
# no capabilities. See docs/toolchain.md for provenance and docs/DECISIONS.md for the design.

# Ubuntu 26.04 (resolute), linux/amd64, pinned by digest. Packages come from the Ubuntu
# snapshot service at a fixed instant; only ca-certificates (needed to reach the snapshot over
# HTTPS) is taken from the image's own archive configuration first.
ARG BASE_IMAGE=ubuntu@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
ARG APT_SNAPSHOT=20261211T000000Z

FROM ${BASE_IMAGE} AS os
ARG APT_SNAPSHOT
ARG BASE_IMAGE
ENV DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates \
 && apt-get update --snapshot "${APT_SNAPSHOT}" \
 && apt-get install -y --no-install-recommends --snapshot "${APT_SNAPSHOT}" python3 \
 && rm -rf /var/lib/apt/lists/*
LABEL org.opencontainers.image.base.name="${BASE_IMAGE}" \
      io.cetc.apt-snapshot="${APT_SNAPSHOT}"

# Historical recipe: Ubuntu GCC 15, Make and the original Makefile/runner (C++23).
FROM os AS baseline
ARG APT_SNAPSHOT
RUN apt-get update --snapshot "${APT_SNAPSHOT}" \
 && apt-get install -y --no-install-recommends --snapshot "${APT_SNAPSHOT}" g++-15 make \
 && rm -rf /var/lib/apt/lists/* \
 && dpkg-query -W -f '${Package}=${Version}\n' g++-15 make python3 > /etc/cetc-packages.txt
USER 65532:65532
ENV HOME=/tmp/home

# Primary environment: mcpp and the toolchain it manages. No host or distribution compiler.
FROM os AS mcpp
ARG MCPP_VERSION=2026.12.12.1
ARG GCC_VERSION=16.2.0
# Release asset of mcpp v2026.12.12.1 (tag commit 15e1dba5b2feea7477b7eb17349422f1e2f2194a).
# The checksum is the one upstream publishes in SHA256SUMS beside the asset; upstream ships no
# independent signature, so it detects corruption, not a compromised release.
ADD --checksum=sha256:35f5da6b7f630fa97ab9fb71fff5e55c3b3c5edc322225b7b9d2ecc5f7b6ff8d \
    https://github.com/mcpp-community/mcpp/releases/download/v${MCPP_VERSION}/mcpp-${MCPP_VERSION}-linux-x86_64.tar.gz \
    /tmp/mcpp.tar.gz
# Root owns the home, so the runtime user (any UID, see scripts/cetc.sh) reads it but cannot
# change it. mcpp locates its home from the binary's location; MCPP_HOME states it anyway.
ENV MCPP_HOME=/opt/mcpp PATH=/opt/mcpp/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    MCPP_NO_COLOR=1
RUN mkdir -p /opt/mcpp \
 && tar -xzf /tmp/mcpp.tar.gz -C /opt/mcpp --strip-components=1 --no-same-owner \
 && rm /tmp/mcpp.tar.gz \
 && test "$(mcpp --version)" = "mcpp ${MCPP_VERSION}"
# Provisioning downloads: the package index, ninja, patchelf, and GCC with its glibc, binutils
# and kernel-header companions.
RUN mcpp toolchain install gcc "${GCC_VERSION}" \
 && mcpp toolchain default "gcc@${GCC_VERSION}"
# stdexec, the P2300 (C++26 std::execution) reference implementation, header-only; GCC 16.2's
# libstdc++ does not provide std::execution senders. Pinned to upstream commit 225947df
# (2026-12-12), not the v0.11.0 tag: v0.11.0 makes GCC 16.2 crash under -fmodules
# (internal compiler error in transfer_defining_module, stdexec/__detail/__query.hpp:167).
# The checksum is of GitHub's archive of that commit, verified when it was pinned.
ARG STDEXEC_COMMIT=225947df8188fe48ebf04f5fd5084cf4bf76f7df
ADD --checksum=sha256:a64a99057194d97fb35c19f98c1c774b96e154c8558c52dae293f34bcdfebc33 \
    https://github.com/NVIDIA/stdexec/archive/${STDEXEC_COMMIT}.tar.gz /tmp/stdexec.tar.gz
RUN mkdir -p /opt/stdexec \
 && tar -xzf /tmp/stdexec.tar.gz -C /opt/stdexec --strip-components=1 --no-same-owner \
        "stdexec-${STDEXEC_COMMIT}/include" "stdexec-${STDEXEC_COMMIT}/LICENSE.txt" \
 && rm /tmp/stdexec.tar.gz \
 && chmod -R a+rX /opt/stdexec
# Warm the per-configuration `import std` caches for every profile of mcpp.toml. The std BMI
# depends on the manifest's language and dialect settings, not on the sources, so stub sources
# suffice; a runtime build that would need another std BMI fails instead of downloading.
COPY mcpp.toml /tmp/warm/mcpp.toml
RUN printf 'import std;\nint main() { std::println("warm"); }\n' > /tmp/stub.cpp \
 && mkdir -p /tmp/warm/src /tmp/warm/tests \
 && cp /tmp/stub.cpp /tmp/warm/src/main.cpp && cp /tmp/stub.cpp /tmp/warm/tests/fuzz.cpp \
 && cd /tmp/warm && for profile in portable native diag; do mcpp build --profile "$profile" || exit 1; done \
 && cd / && rm -rf /tmp/warm /tmp/stub.cpp \
 && chmod -R a+rX /opt/mcpp
LABEL io.cetc.mcpp-version="${MCPP_VERSION}" io.cetc.gcc-version="${GCC_VERSION}" \
      io.cetc.stdexec-commit="${STDEXEC_COMMIT}"
USER 65532:65532
ENV HOME=/tmp/home MCPP_OFFLINE=1 MCPP_NO_AUTO_INSTALL=1
