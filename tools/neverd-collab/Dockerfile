FROM rust:1.89-bookworm AS build
WORKDIR /src
COPY Cargo.toml Cargo.lock Dockerfile LICENSE NOTICE MSGBOARD-LICENSE ./
COPY src ./src
RUN cargo build --release --locked

FROM debian:bookworm-slim
RUN mkdir /data && chown 1000:1000 /data
COPY --from=build /src/target/release/neverd-collab /usr/local/bin/
WORKDIR /usr/share/neverd-collab
COPY LICENSE NOTICE MSGBOARD-LICENSE Cargo.toml Cargo.lock Dockerfile ./
COPY src ./src
ENV NEVERD_COLLAB_DATA=/data NEVERD_COLLAB_LISTEN=0.0.0.0:7860
USER 1000:1000
EXPOSE 7860
ENTRYPOINT ["/usr/local/bin/neverd-collab"]
CMD ["serve"]
