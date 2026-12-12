FROM scratch
COPY --chmod=0555 switch-vault /switch-vault
USER 65532:65532
ENV TMPDIR=/data/tmp
EXPOSE 8443
ENTRYPOINT ["/switch-vault"]
