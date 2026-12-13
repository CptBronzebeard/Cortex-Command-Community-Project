# The lockstep rendezvous server, in a small container. Build it from the repository's root:
#   docker build -f Tools/LockstepRendezvous/Dockerfile -t cortex-lockstep-rendezvous .
#   docker run -d --restart unless-stopped -p 61111:61111/udp cortex-lockstep-rendezvous
# Only the files the server needs are sent to Docker, as Dockerfile.dockerignore lists.

FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends g++ && rm -rf /var/lib/apt/lists/*
WORKDIR /source
COPY external/sources/RakNet/include external/sources/RakNet/include
COPY external/sources/RakNet/src external/sources/RakNet/src
COPY Source/System/LockstepRendezvousProtocol.h Source/System/LockstepRendezvousProtocol.h
COPY Tools/LockstepRendezvous Tools/LockstepRendezvous
RUN sh Tools/LockstepRendezvous/build.sh /LockstepRendezvous

FROM debian:bookworm-slim
COPY --from=build /LockstepRendezvous /usr/local/bin/LockstepRendezvous
USER nobody
EXPOSE 61111/udp
ENTRYPOINT ["/usr/local/bin/LockstepRendezvous"]
