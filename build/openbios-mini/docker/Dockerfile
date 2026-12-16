FROM --platform=linux/amd64 debian:bookworm
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      make xsltproc zip libc6-dev-i386 gcc gcc-multilib-powerpc-linux-gnu fcode-utils \
 && apt-get clean
