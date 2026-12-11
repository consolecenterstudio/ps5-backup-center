FROM ubuntu:24.04@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391

RUN apt-get update -qq \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
        g++ samba smbclient util-linux \
    && useradd --system --no-create-home pbcfixture \
    && rm -rf /var/lib/apt/lists/*

COPY engine/src /src/engine/src
COPY engine/third_party/libsmb2 /src/engine/third_party/libsmb2
COPY engine/third_party/self_update_sha256.c engine/third_party/self_update_sha256.h /src/engine/third_party/
COPY engine/tests/run-smb-integration.sh engine/tests/smb_coordination_test.cpp /src/engine/tests/
COPY engine/tests/smb-fixture /src/engine/tests/smb-fixture

ENTRYPOINT ["sh", "/src/engine/tests/smb-fixture/run.sh"]
